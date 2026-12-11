#!/usr/bin/env bash
set -Eeuo pipefail

script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
source "${script_dir}/aosp-build-workarounds.sh"

temporary_dir="$(mktemp -d)"
trap 'rm -rf -- "$temporary_dir"' EXIT

blueprint="${temporary_dir}/Android.bp"
backup="${temporary_dir}/Android.bp.backup"
ahat_backup="${temporary_dir}/ahat-Android.bp.backup"
hidden_blueprint="${temporary_dir}/unrequested/Android.bp"
hidden_path="${hidden_blueprint}.winand-skip"
runtime_backup="${temporary_dir}/runtime-Android.bp.backup"
art_apex_backup="${temporary_dir}/art-apex-Android.bp.backup"
rust_toolchain_backup="${temporary_dir}/rust-toolchain-Android.bp.backup"
cat >"$blueprint" <<'EOF'
java_sdk_library {
    name: "service-art",
    defaults: ["service-art-defaults"],
}
EOF
cp -- "$blueprint" "${temporary_dir}/Android.bp.expected"

winand_apply_service_art_api_workaround "$blueprint" "$backup"
grep -Fq 'unsafe_ignore_missing_latest_api: true,' "$blueprint"
winand_apply_service_art_api_workaround "$blueprint" "${temporary_dir}/second.backup"
[[ ! -e "${temporary_dir}/second.backup" ]]
winand_restore_service_art_api_workaround "$blueprint" "$backup"
cmp -- "$blueprint" "${temporary_dir}/Android.bp.expected"
[[ ! -e "$backup" ]]

printf 'recovery copy\n' >"$backup"
if winand_restore_service_art_api_workaround \
    "${temporary_dir}/missing/Android.bp" "$backup" \
    2>"${temporary_dir}/restore-error"; then
    printf 'workaround reported success restoring to a missing directory\n' >&2
    exit 1
fi
[[ -f "$backup" ]]
grep -Fq 'No such file or directory' "${temporary_dir}/restore-error"
rm -- "$backup"

cat >"$blueprint" <<'EOF'
java_sdk_library {
    name: "other-module",
}
EOF
cp -- "$blueprint" "${temporary_dir}/Android.bp.expected"
if winand_apply_service_art_api_workaround "$blueprint" "$backup" \
    2>"${temporary_dir}/apply-error"; then
    printf 'workaround accepted a blueprint without service-art\n' >&2
    exit 1
fi
grep -Fq 'expected one service-art module' "${temporary_dir}/apply-error"
cmp -- "$blueprint" "${temporary_dir}/Android.bp.expected"

cat >"$blueprint" <<'EOF'
java_binary_host {
    name: "ahat",
    errorprone: {
        enabled: true,
    },
}

java_binary_host {
    name: "other-host-tool",
    errorprone: {
        enabled: true,
    },
}
EOF
cp -- "$blueprint" "${temporary_dir}/ahat-Android.bp.expected"
winand_disable_ahat_errorprone "$blueprint" "$ahat_backup"
sed -n '/name: "ahat",/,/^}/p' "$blueprint" | grep -Fq 'enabled: false,'
sed -n '/name: "other-host-tool",/,/^}/p' "$blueprint" | grep -Fq 'enabled: true,'
winand_restore_service_art_api_workaround "$blueprint" "$ahat_backup"
cmp -- "$blueprint" "${temporary_dir}/ahat-Android.bp.expected"

mkdir -p "$(dirname -- "$hidden_blueprint")"
printf 'test-only module\n' >"$hidden_blueprint"
winand_hide_unrequested_blueprint "$hidden_blueprint" "$hidden_path"
[[ ! -e "$hidden_blueprint" && -f "$hidden_path" ]]
winand_restore_hidden_blueprint "$hidden_blueprint" "$hidden_path"
cmp -- "$hidden_blueprint" <(printf 'test-only module\n')

cat >"$blueprint" <<'EOF'
runtime_apex {
    name: "com.android.runtime",
    updatable: false,
}

runtime_apex {
    name: "other.apex",
}
EOF
cp -- "$blueprint" "${temporary_dir}/runtime-Android.bp.expected"
winand_disable_unrequested_runtime_apex "$blueprint" "$runtime_backup"
sed -n '/name: "com.android.runtime",/,/^}/p' "$blueprint" | grep -Fq 'enabled: false,'
sed -n '/name: "other.apex",/,/^}/p' "$blueprint" | grep -Fq 'enabled: false,' && {
    printf 'workaround disabled an unrelated APEX\n' >&2
    exit 1
}
winand_restore_service_art_api_workaround "$blueprint" "$runtime_backup"
cmp -- "$blueprint" "${temporary_dir}/runtime-Android.bp.expected"

cat >"$blueprint" <<'EOF'
apex_defaults {
    name: "com.android.art-base-defaults",
    defaults: ["s-launched-apex-module"],
}

apex_defaults {
    name: "other-apex-defaults",
}
EOF
cp -- "$blueprint" "${temporary_dir}/art-apex-Android.bp.expected"
winand_set_art_apex_min_sdk "$blueprint" "$art_apex_backup"
sed -n '/name: "com.android.art-base-defaults",/,/^}/p' "$blueprint" | grep -Fq 'min_sdk_version: "Baklava",'
sed -n '/name: "other-apex-defaults",/,/^}/p' "$blueprint" | grep -Fq 'min_sdk_version: "Baklava",' && {
    printf 'workaround changed unrelated APEX defaults\n' >&2
    exit 1
}
winand_restore_service_art_api_workaround "$blueprint" "$art_apex_backup"
cmp -- "$blueprint" "${temporary_dir}/art-apex-Android.bp.expected"

cat >"$blueprint" <<'EOF'
rust_stdlib_prebuilt_host {
    name: "libstd.linux-x86",
}
EOF
cp -- "$blueprint" "${temporary_dir}/rust-toolchain-Android.bp.expected"
winand_add_rust_static_std_default "$blueprint" "$rust_toolchain_backup"
grep -Fq 'cc_defaults_rust_static_std {' "$blueprint"
grep -Fq 'name: "rust_static_std",' "$blueprint"
winand_add_rust_static_std_default "$blueprint" "${temporary_dir}/unused.backup"
[[ ! -e "${temporary_dir}/unused.backup" ]]
winand_restore_service_art_api_workaround "$blueprint" "$rust_toolchain_backup"
cmp -- "$blueprint" "${temporary_dir}/rust-toolchain-Android.bp.expected"

printf 'AOSP build workaround checks passed\n'
