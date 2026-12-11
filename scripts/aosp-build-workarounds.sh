#!/usr/bin/env bash

winand_apply_service_art_api_workaround() {
    local blueprint="$1"
    local backup="$2"
    local match_count

    [[ -f "$blueprint" ]] || {
        printf 'error: missing ART service blueprint: %s\n' "$blueprint" >&2
        return 1
    }
    if grep -Fq 'unsafe_ignore_missing_latest_api: true,' "$blueprint"; then
        return 0
    fi

    [[ -n "$backup" ]] || {
        printf 'error: missing backup path for ART service blueprint\n' >&2
        return 1
    }

    match_count="$(grep -Ec '^[[:space:]]*name: "service-art",$' "$blueprint" || true)"
    [[ "$match_count" == 1 ]] || {
        printf 'error: expected one service-art module in %s, found %s\n' \
            "$blueprint" "${match_count:-0}" >&2
        return 1
    }

    cp -p -- "$blueprint" "$backup" || return 1
    if ! sed -i \
        '/^[[:space:]]*name: "service-art",$/a\    unsafe_ignore_missing_latest_api: true,' \
        "$blueprint"; then
        if cp -p -- "$backup" "$blueprint"; then
            rm -f -- "$backup"
        fi
        return 1
    fi
}

winand_disable_ahat_errorprone() {
    local blueprint="$1"
    local backup="$2"
    local module_block
    local module_count
    local errorprone_count
    local enabled_count
    local disabled_count

    [[ -f "$blueprint" ]] || {
        printf 'error: missing ART ahat blueprint: %s\n' "$blueprint" >&2
        return 1
    }
    module_count="$(grep -Ec '^[[:space:]]*name: "ahat",$' "$blueprint" || true)"
    [[ "$module_count" == 1 ]] || {
        printf 'error: expected one ahat module in %s, found %s\n' \
            "$blueprint" "${module_count:-0}" >&2
        return 1
    }

    module_block="$(sed -n '/^[[:space:]]*name: "ahat",$/,/^}/p' "$blueprint")"
    errorprone_count="$(grep -Ec '^[[:space:]]*errorprone: \{$' <<<"$module_block" || true)"
    enabled_count="$(grep -Ec '^[[:space:]]*enabled: true,$' <<<"$module_block" || true)"
    disabled_count="$(grep -Ec '^[[:space:]]*enabled: false,$' <<<"$module_block" || true)"
    [[ "$errorprone_count" == 1 ]] || {
        printf 'error: expected one Error Prone block in ahat module in %s, found %s\n' \
            "$blueprint" "${errorprone_count:-0}" >&2
        return 1
    }
    if [[ "$disabled_count" == 1 && "$enabled_count" == 0 ]]; then
        return 0
    fi
    [[ "$enabled_count" == 1 && "$disabled_count" == 0 ]] || {
        printf 'error: expected one enabled Error Prone setting in ahat module in %s\n' \
            "$blueprint" >&2
        return 1
    }
    [[ -n "$backup" ]] || {
        printf 'error: missing backup path for ART ahat blueprint\n' >&2
        return 1
    }

    cp -p -- "$blueprint" "$backup" || return 1
    if ! sed -i \
        '/^[[:space:]]*name: "ahat",$/,/^}/ { /^[[:space:]]*errorprone: {$/,/^[[:space:]]*},$/ s/^[[:space:]]*enabled: true,$/        enabled: false,/; }' \
        "$blueprint"; then
        if cp -p -- "$backup" "$blueprint"; then
            rm -f -- "$backup"
        fi
        return 1
    fi

    module_block="$(sed -n '/^[[:space:]]*name: "ahat",$/,/^}/p' "$blueprint")"
    if ! grep -Fq 'enabled: false,' <<<"$module_block"; then
        if cp -p -- "$backup" "$blueprint"; then
            rm -f -- "$backup"
        fi
        printf 'error: could not disable Error Prone for ahat in %s\n' "$blueprint" >&2
        return 1
    fi
}

winand_hide_unrequested_blueprint() {
    local blueprint="$1"
    local hidden="$2"

    [[ -f "$blueprint" ]] || {
        printf 'error: missing unrequested AOSP blueprint: %s\n' "$blueprint" >&2
        return 1
    }
    [[ ! -e "$hidden" ]] || {
        printf 'error: refusing to overwrite existing hidden blueprint: %s\n' "$hidden" >&2
        return 1
    }
    mv -- "$blueprint" "$hidden"
}

winand_restore_hidden_blueprint() {
    local blueprint="$1"
    local hidden="$2"

    [[ -f "$hidden" ]] || return 0
    [[ ! -e "$blueprint" ]] || {
        printf 'error: refusing to overwrite blueprint while restoring: %s\n' "$blueprint" >&2
        return 1
    }
    mv -- "$hidden" "$blueprint"
}

winand_disable_unrequested_runtime_apex() {
    local blueprint="$1"
    local backup="$2"
    local module_count
    local module_block

    [[ -f "$blueprint" ]] || {
        printf 'error: missing Bionic runtime APEX blueprint: %s\n' "$blueprint" >&2
        return 1
    }
    module_count="$(grep -Ec '^[[:space:]]*name: "com\.android\.runtime",$' "$blueprint" || true)"
    [[ "$module_count" == 1 ]] || {
        printf 'error: expected one com.android.runtime module in %s, found %s\n' \
            "$blueprint" "${module_count:-0}" >&2
        return 1
    }

    module_block="$(sed -n '/^[[:space:]]*name: "com\.android\.runtime",$/,/^}/p' "$blueprint")"
    if grep -Fq 'enabled: false,' <<<"$module_block"; then
        return 0
    fi
    [[ -n "$backup" ]] || {
        printf 'error: missing backup path for Bionic runtime APEX blueprint\n' >&2
        return 1
    }

    cp -p -- "$blueprint" "$backup" || return 1
    if ! sed -i \
        '/^[[:space:]]*name: "com\.android\.runtime",$/a\    enabled: false,' \
        "$blueprint"; then
        if cp -p -- "$backup" "$blueprint"; then
            rm -f -- "$backup"
        fi
        return 1
    fi

    module_block="$(sed -n '/^[[:space:]]*name: "com\.android\.runtime",$/,/^}/p' "$blueprint")"
    if ! grep -Fq 'enabled: false,' <<<"$module_block"; then
        if cp -p -- "$backup" "$blueprint"; then
            rm -f -- "$backup"
        fi
        printf 'error: could not disable the unrequested runtime APEX in %s\n' "$blueprint" >&2
        return 1
    fi
}

winand_set_art_apex_min_sdk() {
    local blueprint="$1"
    local backup="$2"
    local match_count
    local defaults_block

    [[ -f "$blueprint" ]] || {
        printf 'error: missing ART APEX blueprint: %s\n' "$blueprint" >&2
        return 1
    }
    match_count="$(grep -Ec '^[[:space:]]*name: "com\.android\.art-base-defaults",$' "$blueprint" || true)"
    [[ "$match_count" == 1 ]] || {
        printf 'error: expected one com.android.art-base-defaults module in %s, found %s\n' \
            "$blueprint" "${match_count:-0}" >&2
        return 1
    }

    defaults_block="$(sed -n '/^[[:space:]]*name: "com\.android\.art-base-defaults",$/,/^}/p' "$blueprint")"
    if grep -Fq 'min_sdk_version: "Baklava",' <<<"$defaults_block"; then
        return 0
    fi
    [[ -n "$backup" ]] || {
        printf 'error: missing backup path for ART APEX blueprint\n' >&2
        return 1
    }

    cp -p -- "$blueprint" "$backup" || return 1
    if ! sed -i \
        '/^[[:space:]]*name: "com\.android\.art-base-defaults",$/a\    min_sdk_version: "Baklava",' \
        "$blueprint"; then
        if cp -p -- "$backup" "$blueprint"; then
            rm -f -- "$backup"
        fi
        return 1
    fi

    defaults_block="$(sed -n '/^[[:space:]]*name: "com\.android\.art-base-defaults",$/,/^}/p' "$blueprint")"
    if ! grep -Fq 'min_sdk_version: "Baklava",' <<<"$defaults_block"; then
        if cp -p -- "$backup" "$blueprint"; then
            rm -f -- "$backup"
        fi
        printf 'error: could not set ART APEX min_sdk_version in %s\n' "$blueprint" >&2
        return 1
    fi
}

winand_add_rust_static_std_default() {
    local blueprint="$1"
    local backup="$2"
    local definition

    [[ -f "$blueprint" ]] || {
        printf 'error: missing Rust toolchain blueprint: %s\n' "$blueprint" >&2
        return 1
    }
    if grep -Fq 'name: "rust_static_std",' "$blueprint"; then
        return 0
    fi
    [[ -n "$backup" ]] || {
        printf 'error: missing backup path for Rust toolchain blueprint\n' >&2
        return 1
    }

    cp -p -- "$blueprint" "$backup" || return 1
    definition=$'\ncc_defaults_rust_static_std {\n    name: "rust_static_std",\n}\n'
    if ! printf '%s' "$definition" >>"$blueprint"; then
        if cp -p -- "$backup" "$blueprint"; then
            rm -f -- "$backup"
        fi
        return 1
    fi
    grep -Fq 'name: "rust_static_std",' "$blueprint" || {
        if cp -p -- "$backup" "$blueprint"; then
            rm -f -- "$backup"
        fi
        printf 'error: could not add rust_static_std default to %s\n' "$blueprint" >&2
        return 1
    }
}

winand_restore_service_art_api_workaround() {
    local blueprint="$1"
    local backup="$2"

    [[ -f "$backup" ]] || return 0
    cp -p -- "$backup" "$blueprint" || return 1
    rm -f -- "$backup"
}
