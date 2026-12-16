#!/usr/bin/env bash
set -Eeuo pipefail

readonly manifest_revision="ca5ae5d0d9caa5c93c6af2c1770b698ebe58b821"
readonly art_revision="17abc0efe3aaf5bf18abc9de2c3c9d01f7af84d2"
# Keep this checkout limited to Soong, ART, and the source/prebuilt projects
# needed by libart and host dex2oat. Do not replace this with an unqualified
# `repo sync`: a full platform checkout is hundreds of GiB.
readonly aosp_projects=(
    art
    bionic
    build/blueprint
    build/make
    build/release
    build/soong
    device/generic/common
    device/generic/x86_64
    external/abseil-cpp
    external/arm-optimized-routines
    external/boringssl
    external/cpu_features
    external/dlmalloc
    external/expat
    external/fmtlib
    external/gwp_asan
    external/go-cmp
    external/googletest
    external/golang-protobuf
    external/icu
    external/libcap
    external/libcxx
    external/libcxxabi
    external/lz4
    external/libpng
    external/libxml2
    external/llvm-libc
    external/perfetto
    external/pogreb
    external/protobuf
    external/rust/android-crates-io
    external/rust/cxx
    external/scudo
    external/selinux
    external/sqlite
    external/starlark-go
    external/tinyxml2
    external/vixl
    external/lzma
    external/zstd
    external/zlib
    frameworks/libs/modules-utils
    frameworks/native
    frameworks/proto_logging
    hardware/interfaces
    kernel/configs
    libnativehelper
    libcore
    packages/modules/StatsD
    packages/modules/common
    prebuilts/build-tools
    prebuilts/clang/host/linux-x86
    prebuilts/gcc/linux-x86/host/x86_64-linux-glibc2.17-4.8
    prebuilts/go/linux-x86
    prebuilts/jdk/jdk21
    prebuilts/jdk/jdk25
    prebuilts/misc
    prebuilts/r8
    prebuilts/rust
    prebuilts/rust-toolchain/linux-x86
    prebuilts/siso
    prebuilts/sdk
    prebuilts/tools
    system/core
    system/hardware/interfaces
    system/apex
    system/libbase
    system/libartpalette
    system/libprocinfo
    system/libsysprop
    system/logging
    system/libziparchive
    system/sepolicy
    system/tools/aidl
    system/tools/hidl
    system/tools/sysprop
    system/tools/xsdc
    system/unwinding
    test/app_compat/csuite
    toolchain/pgo-profiles
)
# These projects were fetched while checking the former whole-APEX build
# target. Keep accepting them in an existing sparse checkout without syncing
# them or deleting any of the user's AOSP source.
readonly aosp_preserved_projects=(
    dalvik
    external/avb
    external/e2fsprogs
    external/erofs-utils
    external/f2fs-tools
    system/extras
)
# These projects provide Soong plugins for module types used by Android.bp
# files in the scanned ART/system source roots: AIDL, XSD, and compatibility
# suite tests. toolchain/pgo-profiles is required by
# build/make/core/soong_config.mk; prebuilts/rust-toolchain/linux-x86 supplies
# rustc for dex2oat's generated Rust static libraries; external/rust/android-
# crates-io supplies protoc-gen-rs for Rust protobuf generation; packages/modules/StatsD
# supplies ART's stats libraries; frameworks/libs/modules-utils supplies
# libmodules-utils-build; packages/modules/common provides shared SDK metadata;
# perfetto supplies heapprofd_client_api; abseil-cpp supplies aprotoc's
# absl_log_initialize dependency; dalvik supplies the dexdeps host tool needed
# expat supplies host libjavacore's XML parser; frameworks/native provides
# target binder dependencies; hardware/interfaces and system/hardware/interfaces
# provide HAL modules and shared Soong configuration, with system/tools/hidl and
# kernel/configs supplying the corresponding Soong plugins/rules;
# cpu_features and dlmalloc supply ART native dependencies; external/zstd and
# system/libprocinfo provide libzstd and libprocinfo for libunwindstack; system/apex
# provides module types imported by packages/modules/common. The
# temporary rust_static_std declaration selects Rust stdlib variants.
# proto_logging supplies ART's stats-log-api-gen; prebuilts/misc supplies xsdc's
# legacy commons-cli jar. JDK 25 provides xsdc's host runtime
# for the sparse system/apex project;
# external/go-cmp is a bootstrap dependency of golang-protobuf's generated
# module graph; prebuilts/siso is Soong's default Linux build executor.

winand_root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)"
source "${winand_root}/scripts/aosp-projects.sh"
source "${winand_root}/scripts/aosp-build-workarounds.sh"
aosp_root="${WINAND_AOSP_ROOT:-${HOME}/src/aosp-winand}"
art_source_state="${WINAND_ART_SOURCE_STATE:-unpatched}"
case "$art_source_state" in
    unpatched)
        default_output_dir="${winand_root}/build/art-prebuilts-unpatched"
        ;;
    wuge-runtime-adapter)
        default_output_dir="${winand_root}/build/art-prebuilts-wuge-runtime"
        ;;
    *)
        printf 'error: WINAND_ART_SOURCE_STATE must be unpatched or wuge-runtime-adapter (found %s)\n' \
            "$art_source_state" >&2
        exit 1
        ;;
esac
output_dir="${WINAND_ART_OUTPUT:-$default_output_dir}"
if [[ "$output_dir" != /* ]]; then
    output_dir="${winand_root}/${output_dir}"
fi
cpu_jobs="$(nproc)"
memory_jobs="$(awk '/^MemTotal:/ { print int($2 / 1024 / 4096) }' /proc/meminfo)"
(( memory_jobs > 0 )) || memory_jobs=1
jobs="${WINAND_ART_JOBS:-$((cpu_jobs < memory_jobs ? cpu_jobs : memory_jobs))}"
wuge_runtime_patch_file="${winand_root}/art-wuge-runtime.patch"
applied_wuge_runtime_patch=0
service_art_workaround_applied=0
service_art_backup=""
ahat_errorprone_workaround_applied=0
ahat_errorprone_backup=""
fake_statsd_blueprint_hidden=0
fake_statsd_blueprint=""
fake_statsd_hidden_path=""
runtime_apex_workaround_applied=0
runtime_apex_backup=""
art_apex_min_sdk_workaround_applied=0
art_apex_backup=""
rust_static_std_workaround_applied=0
rust_toolchain_backup=""
product_makefile=""
product_backup=""

fail() {
    printf 'error: %s\n' "$*" >&2
    exit 1
}

[[ -r /proc/sys/kernel/osrelease ]] || fail "run this script inside Linux Ubuntu"
if [[ "${WINAND_ART_ALLOW_NATIVE_LINUX:-0}" != 1 ]]; then
    grep -qi microsoft /proc/sys/kernel/osrelease || fail "run this script inside WSL Ubuntu"
fi
[[ -f /etc/os-release ]] || fail "cannot identify the WSL distribution"
source /etc/os-release
[[ "${ID:-}" == ubuntu && "${VERSION_ID:-}" == "24.04" ]] || \
    fail "Ubuntu 24.04 is required (found ${PRETTY_NAME:-unknown})"

readonly build_packages=(
    bc binutils bison build-essential ccache curl flex fontconfig git git-lfs gnupg gperf
    imagemagick lib32readline-dev lib32z1-dev libelf-dev libncurses-dev
    libssl-dev libxml2-utils lz4 openjdk-21-jdk pngcrush python3 repo
    rsync schedtool squashfs-tools xsltproc zip zlib1g-dev
)
missing_packages=()
for package in "${build_packages[@]}"; do
    dpkg-query -W -f='${db:Status-Status}' "$package" 2>/dev/null | grep -qx installed || \
        missing_packages+=("$package")
done
if ((${#missing_packages[@]})); then
    sudo apt-get update
    sudo apt-get install -y --no-install-recommends "${missing_packages[@]}"
fi

for tool in git repo curl sha256sum file readelf; do
    command -v "$tool" >/dev/null 2>&1 || \
        fail "missing '$tool'; install the Android build prerequisites listed in docs/design/1-AOT-Translation.md"
done
[[ "$jobs" =~ ^[1-9][0-9]*$ ]] || fail "WINAND_ART_JOBS must be a positive integer"

mkdir -p "$(dirname -- "$aosp_root")" "$aosp_root"

export WINAND_ART_ALLOWED_PROJECTS=" ${aosp_projects[*]} ${aosp_preserved_projects[*]} "
validate_existing_projects() {
    local project_list="$1"
    local unexpected_projects=""
    local project

    while IFS= read -r project; do
        [[ -n "$project" ]] || continue
        case "$WINAND_ART_ALLOWED_PROJECTS" in
            *" $project "*) ;;
            *) unexpected_projects+="${project}, " ;;
        esac
    done <<<"$project_list"

    [[ -z "$unexpected_projects" ]] || fail \
        "WINAND_AOSP_ROOT contains projects outside the ART build subset (${unexpected_projects%, }). Use a sparse root; the script will not delete your source."
}

if [[ -d "${aosp_root}/.repo" ]]; then
    existing_projects="$(cd "$aosp_root" && repo list --path-only)" || \
        fail "cannot inspect existing repo checkouts in ${aosp_root}"
    validate_existing_projects "$existing_projects"
fi

manifest_head="$(git -C "${aosp_root}/.repo/manifests" rev-parse HEAD 2>/dev/null || true)"
if [[ ! -d "${aosp_root}/.repo" || "$manifest_head" != "$manifest_revision" ]]; then
    (
        cd "$aosp_root"
        repo init -u https://android.googlesource.com/platform/manifest \
            -b "$manifest_revision" --depth=1
    )
fi

manifest_head="$(git -C "${aosp_root}/.repo/manifests" rev-parse HEAD 2>/dev/null || true)"
[[ "$manifest_head" == "$manifest_revision" ]] || \
    fail "AOSP manifest must be ${manifest_revision}; found ${manifest_head:-missing}."

existing_projects="$(cd "$aosp_root" && repo list --path-only)"
validate_existing_projects "$existing_projects"

printf 'Syncing %d pinned AOSP projects for libart and dex2oat at %s\n' \
    "${#aosp_projects[@]}" "$manifest_revision"
(
    cd "$aosp_root"
    repo sync -c --no-tags -j "$jobs" "${aosp_projects[@]}"
)
existing_projects="$(cd "$aosp_root" && repo list --path-only)"
for project in "${aosp_projects[@]}"; do
    winand_repo_list_contains_path "$project" "$existing_projects" || \
        fail "Sparse sync did not check out required AOSP project: ${project}"
done
dirty_projects=""
while IFS= read -r project; do
    [[ -n "$project" ]] || continue
    if ! git -C "$aosp_root/$project" diff --quiet || \
       [[ -n "$(git -C "$aosp_root/$project" ls-files --others --exclude-standard)" ]]; then
        dirty_projects+="${project}, "
    fi
done <<<"$existing_projects"
[[ -z "$dirty_projects" ]] || \
    fail "AOSP sparse checkout has modified or untracked source files; use a clean checkout: ${dirty_projects%, }"

actual_art_revision="$(git -C "${aosp_root}/art" rev-parse HEAD)"
[[ "$actual_art_revision" == "$art_revision" ]] || \
    fail "platform/art must be ${art_revision}; manifest selected ${actual_art_revision}"
# The pinned ART Android.bp declares NOTICE as its license text.
art_notice="${aosp_root}/art/NOTICE"
[[ -s "$art_notice" ]] || fail "AOSP ART license and notices are missing: ${art_notice}"
git -C "${aosp_root}/art" diff --quiet || \
    fail "platform/art has local tracked changes; use a clean AOSP checkout"
[[ -z "$(git -C "${aosp_root}/art" status --porcelain --untracked-files=all)" ]] || \
    fail "platform/art has local or untracked files; use a clean AOSP checkout"

if [[ "$art_source_state" == wuge-runtime-adapter ]]; then
    [[ -f "$wuge_runtime_patch_file" ]] || fail \
        "Missing ART runtime publication adapter ${wuge_runtime_patch_file}"
    git -C "${aosp_root}/art" apply --check "$wuge_runtime_patch_file" || \
        fail "art-wuge-runtime.patch does not apply to the pinned platform/art checkout"
    git -C "${aosp_root}/art" apply "$wuge_runtime_patch_file"
    applied_wuge_runtime_patch=1
fi

restore_patch() {
    if [[ -n "$product_backup" ]]; then
        winand_restore_service_art_api_workaround "$product_makefile" "$product_backup" || \
            printf 'warning: could not restore ART product makefile; backup at %s\n' "$product_backup" >&2
    fi
    if (( rust_static_std_workaround_applied )); then
        if winand_restore_service_art_api_workaround \
            "${aosp_root}/prebuilts/rust-toolchain/linux-x86/Android.bp" \
            "$rust_toolchain_backup"; then
            rust_static_std_workaround_applied=0
            rust_toolchain_backup=""
        else
            printf 'warning: failed to restore prebuilts/rust-toolchain/linux-x86/Android.bp; backup preserved at %s\n' \
                "$rust_toolchain_backup" >&2
        fi
    fi
    if (( art_apex_min_sdk_workaround_applied )); then
        if winand_restore_service_art_api_workaround \
            "${aosp_root}/art/build/apex/Android.bp" "$art_apex_backup"; then
            art_apex_min_sdk_workaround_applied=0
            art_apex_backup=""
        else
            printf 'warning: failed to restore art/build/apex/Android.bp; backup preserved at %s\n' \
                "$art_apex_backup" >&2
        fi
    fi
    if (( runtime_apex_workaround_applied )); then
        if winand_restore_service_art_api_workaround \
            "${aosp_root}/bionic/apex/Android.bp" "$runtime_apex_backup"; then
            runtime_apex_workaround_applied=0
            runtime_apex_backup=""
        else
            printf 'warning: failed to restore bionic/apex/Android.bp; backup preserved at %s\n' \
                "$runtime_apex_backup" >&2
        fi
    fi
    if (( fake_statsd_blueprint_hidden )); then
        if winand_restore_hidden_blueprint "$fake_statsd_blueprint" "$fake_statsd_hidden_path"; then
            fake_statsd_blueprint_hidden=0
            fake_statsd_blueprint=""
            fake_statsd_hidden_path=""
        else
            printf 'warning: failed to restore ART test blueprint; file preserved at %s\n' \
                "$fake_statsd_hidden_path" >&2
        fi
    fi
    if (( ahat_errorprone_workaround_applied )); then
        if winand_restore_service_art_api_workaround \
            "${aosp_root}/art/tools/ahat/Android.bp" \
            "$ahat_errorprone_backup"; then
            ahat_errorprone_workaround_applied=0
            ahat_errorprone_backup=""
        else
            printf 'warning: failed to restore art/tools/ahat/Android.bp; backup preserved at %s\n' \
                "$ahat_errorprone_backup" >&2
        fi
    fi
    if (( service_art_workaround_applied )); then
        if winand_restore_service_art_api_workaround \
            "${aosp_root}/art/libartservice/service/Android.bp" \
            "$service_art_backup"; then
            service_art_workaround_applied=0
            service_art_backup=""
        else
            printf 'warning: failed to restore art/libartservice/service/Android.bp; backup preserved at %s\n' \
                "$service_art_backup" >&2
        fi
    fi
    if (( applied_wuge_runtime_patch )); then
        git -C "${aosp_root}/art" apply --reverse "$wuge_runtime_patch_file" || \
            printf 'warning: failed to reverse WUGE ART runtime adapter in %s\n' \
                "${aosp_root}/art" >&2
        applied_wuge_runtime_patch=0
    fi
    if (( ! service_art_workaround_applied )) && [[ -n "$service_art_backup" ]]; then
        rm -f -- "$service_art_backup"
        service_art_backup=""
    fi
    if (( ! ahat_errorprone_workaround_applied )) && [[ -n "$ahat_errorprone_backup" ]]; then
        rm -f -- "$ahat_errorprone_backup"
        ahat_errorprone_backup=""
    fi
    if (( ! runtime_apex_workaround_applied )) && [[ -n "$runtime_apex_backup" ]]; then
        rm -f -- "$runtime_apex_backup"
        runtime_apex_backup=""
    fi
    if (( ! art_apex_min_sdk_workaround_applied )) && [[ -n "$art_apex_backup" ]]; then
        rm -f -- "$art_apex_backup"
        art_apex_backup=""
    fi
    if (( ! rust_static_std_workaround_applied )) && [[ -n "$rust_toolchain_backup" ]]; then
        rm -f -- "$rust_toolchain_backup"
        rust_toolchain_backup=""
    fi
}
trap restore_patch EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

service_art_blueprint="${aosp_root}/art/libartservice/service/Android.bp"
if ! grep -Fq 'unsafe_ignore_missing_latest_api: true,' "$service_art_blueprint"; then
    service_art_backup="$(mktemp)" || fail "cannot create temporary ART service backup"
    cp -p -- "$service_art_blueprint" "$service_art_backup" || \
        fail "cannot back up the ART service blueprint"
    service_art_workaround_applied=1
    winand_apply_service_art_api_workaround \
        "$service_art_blueprint" "$service_art_backup" || \
        fail "cannot apply temporary service-art API workaround"
    printf 'Temporarily skipping service-art latest-API tracking validation; service-art is not a requested build target\n'
fi

ahat_blueprint="${aosp_root}/art/tools/ahat/Android.bp"
ahat_module_block="$(sed -n '/^[[:space:]]*name: "ahat",$/,/^}/p' "$ahat_blueprint")"
if grep -Fq 'enabled: true,' <<<"$ahat_module_block"; then
    ahat_errorprone_backup="$(mktemp)" || fail "cannot create temporary ahat blueprint backup"
    cp -p -- "$ahat_blueprint" "$ahat_errorprone_backup" || \
        fail "cannot back up the ahat blueprint"
    ahat_errorprone_workaround_applied=1
    winand_disable_ahat_errorprone \
        "$ahat_blueprint" "$ahat_errorprone_backup" || \
        fail "cannot disable Error Prone for unrelated ahat host tool"
    printf 'Temporarily disabling explicit Error Prone for unrelated ahat host tool\n'
fi

fake_statsd_blueprint="${aosp_root}/art/test/testing/art_fake_com.android.os.statsd/Android.bp"
fake_statsd_hidden_path="${fake_statsd_blueprint}.winand-skip"
winand_hide_unrequested_blueprint "$fake_statsd_blueprint" "$fake_statsd_hidden_path" || \
    fail "cannot exclude unrelated ART fake StatsD APEX test fixture"
fake_statsd_blueprint_hidden=1
printf 'Temporarily excluding the ART fake StatsD APEX test fixture from Soong analysis\n'


runtime_apex_blueprint="${aosp_root}/bionic/apex/Android.bp"
runtime_apex_backup="$(mktemp)" || fail "cannot create temporary Bionic APEX backup"
cp -p -- "$runtime_apex_blueprint" "$runtime_apex_backup" || \
    fail "cannot back up the Bionic runtime APEX blueprint"
runtime_apex_workaround_applied=1
winand_disable_unrequested_runtime_apex \
    "$runtime_apex_blueprint" "$runtime_apex_backup" || \
    fail "cannot disable unrequested com.android.runtime APEX"
printf 'Temporarily disabling unrequested com.android.runtime APEX for the Soong-only target build\n'

art_apex_blueprint="${aosp_root}/art/build/apex/Android.bp"
art_apex_backup="$(mktemp)" || fail "cannot create temporary ART APEX backup"
cp -p -- "$art_apex_blueprint" "$art_apex_backup" || \
    fail "cannot back up the ART APEX blueprint"
art_apex_min_sdk_workaround_applied=1
winand_set_art_apex_min_sdk "$art_apex_blueprint" "$art_apex_backup" || \
    fail "cannot set the Baklava min_sdk_version for ART APEX variants"
printf 'Temporarily setting min_sdk_version=Baklava on shared ART APEX defaults\n'

rust_toolchain_blueprint="${aosp_root}/prebuilts/rust-toolchain/linux-x86/Android.bp"
if ! grep -Fq 'name: "rust_static_std",' "$rust_toolchain_blueprint"; then
    rust_toolchain_backup="$(mktemp)" || fail "cannot create temporary Rust toolchain backup"
    rust_static_std_workaround_applied=1
    winand_add_rust_static_std_default \
        "$rust_toolchain_blueprint" "$rust_toolchain_backup" || \
        fail "cannot add missing rust_static_std host defaults module"
    printf 'Temporarily restoring the sparse tree rust_static_std defaults module\n'
fi

export OVERRIDE_PRODUCT_EXTRA_VNDK_VERSIONS=" "
# Soong reads PRODUCT_SOURCE_ROOT_DIRS from product configuration, which
# overrides a value inherited from the shell.
product_makefile="${aosp_root}/build/make/target/product/module_x86_64.mk"
product_backup_path="$(mktemp)"
cp -p -- "$product_makefile" "$product_backup_path" || fail "cannot back up ART product makefile"
product_backup="$product_backup_path"
cat >>"$product_makefile" <<'EOF'

# Unrelated services and matrices depend on metadata outside this sparse tree.
PRODUCT_SOURCE_ROOT_DIRS += \
    -frameworks/native/services/serialservice/ \
    -hardware/interfaces/automotive/vehicle/ \
    -hardware/interfaces/compatibility_matrices/
EOF
cd "$aosp_root"
source build/envsetup.sh
lunch "$winand_aosp_lunch_target"
libart_target="out/soong/.intermediates/art/runtime/libart/android_x86_64_shared_apex36/unstripped/libart.so"
ALLOW_MISSING_DEPENDENCIES=true TARGET_BUILD_UNBUNDLED=true \
    m -j"$jobs" "$libart_target" dex2oat

libart="${aosp_root}/${libart_target}"
# This is the Linux host tool run by Soong under WSL, not Android's target dex2oat64.
dex2oat="${aosp_root}/out/host/linux-x86/bin/dex2oat"
[[ -f "$libart" ]] || fail "Soong did not produce target ART library at ${libart}"
[[ -f "$dex2oat" ]] || fail "Soong did not produce host dex2oat at ${dex2oat}"

readelf -h "$libart" | grep -q 'Machine:.*X86-64' || fail "libart.so is not x86-64 ELF"
readelf -h "$dex2oat" | grep -q 'Machine:.*X86-64' || fail "dex2oat is not x86-64 ELF"
mkdir -p "$output_dir"
install -m 0644 "$libart" "${output_dir}/libart.so"
install -m 0755 "$dex2oat" "${output_dir}/dex2oat"
install -m 0644 "$art_notice" "${output_dir}/AOSP-ART-LICENSE"
install -m 0644 "$art_notice" "${output_dir}/AOSP-ART-NOTICE"
{
    cat <<EOF
format=winand-art-prebuilts-v1
aosp_manifest_revision=${manifest_revision}
art_base_commit=${art_revision}
art_source_state=${art_source_state}
target_product=${TARGET_PRODUCT}
EOF
    if [[ "$art_source_state" == wuge-runtime-adapter ]]; then
        patch_sha256="$(sha256sum "$wuge_runtime_patch_file" | cut -d ' ' -f 1)"
        printf 'art_wuge_runtime_patch_sha256=%s\n' "$patch_sha256"
    fi
} >"${output_dir}/BUILD-METADATA.txt"
(cd "$output_dir" && sha256sum libart.so dex2oat > SHA256SUMS)

printf '%s ART artifacts written to %s\n' "$art_source_state" "$output_dir"
cat "${output_dir}/BUILD-METADATA.txt"
cat "${output_dir}/SHA256SUMS"
