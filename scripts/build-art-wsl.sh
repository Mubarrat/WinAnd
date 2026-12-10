#!/usr/bin/env bash
set -Eeuo pipefail

readonly manifest_revision="ad156f32caaa06dae91c02d443f6a8fe210eaa54"
readonly art_revision="b753cf97923c3695338d21466fa14c57b480a59a"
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
    external/boringssl
    external/cpu_features
    external/dlmalloc
    external/fmtlib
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
    external/pogreb
    external/protobuf
    external/rust/android-crates-io
    external/rust/cxx
    external/selinux
    external/sqlite
    external/starlark-go
    external/tinyxml2
    external/vixl
    external/lzma
    external/zstd
    external/zlib
    libnativehelper
    libcore
    prebuilts/build-tools
    prebuilts/clang/host/linux-x86
    prebuilts/gcc/linux-x86/host/x86_64-linux-glibc2.17-4.8
    prebuilts/go/linux-x86
    prebuilts/jdk/jdk21
    prebuilts/r8
    prebuilts/rust
    prebuilts/rust-toolchain/linux-x86
    prebuilts/siso
    prebuilts/sdk
    system/core
    system/libbase
    system/libprocinfo
    system/logging
    system/libziparchive
    system/sepolicy
    system/tools/aidl
    system/tools/xsdc
    system/unwinding
    test/app_compat/csuite
    toolchain/pgo-profiles
)
# These projects provide Soong plugins for module types used by Android.bp
# files in the scanned ART/system source roots: AIDL, XSD, and compatibility
# suite tests. toolchain/pgo-profiles is required by
# build/make/core/soong_config.mk; prebuilts/rust-toolchain/linux-x86 supplies
# rustc for dex2oat's generated Rust static libraries; external/rust/android-
# crates-io supplies protoc-gen-rs for Rust protobuf generation; abseil-cpp
# supplies aprotoc's absl_log_initialize dependency; cpu_features supplies
# ART's libcpu_features and dlmalloc dependencies; external/zstd,
# prebuilts/rust, and system/libprocinfo provide libzstd, rust_static_std, and
# libprocinfo for libunwindstack;
# external/go-cmp is a bootstrap dependency of golang-protobuf's generated
# module graph; prebuilts/siso is Soong's default Linux build executor.

winand_root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)"
source "${winand_root}/scripts/aosp-projects.sh"
source "${winand_root}/scripts/aosp-build-workarounds.sh"
aosp_root="${WINAND_AOSP_ROOT:-${HOME}/src/aosp-winand}"
output_dir="${WINAND_ART_OUTPUT:-${winand_root}/build/art-prebuilts}"
if [[ "$output_dir" != /* ]]; then
    output_dir="${winand_root}/${output_dir}"
fi
cpu_jobs="$(nproc)"
memory_jobs="$(awk '/^MemTotal:/ { print int($2 / 1024 / 4096) }' /proc/meminfo)"
(( memory_jobs > 0 )) || memory_jobs=1
jobs="${WINAND_ART_JOBS:-$((cpu_jobs < memory_jobs ? cpu_jobs : memory_jobs))}"
patch_file="${winand_root}/art-winand.patch"
patched_by_script=0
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

export WINAND_ART_ALLOWED_PROJECTS=" ${aosp_projects[*]} "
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
git -C "${aosp_root}/art" diff --quiet || \
    fail "platform/art has local tracked changes; use a clean AOSP checkout"
[[ -z "$(git -C "${aosp_root}/art" status --porcelain --untracked-files=all)" ]] || \
    fail "platform/art has local or untracked files; use a clean AOSP checkout"

git -C "${aosp_root}/art" apply --check "$patch_file" || \
    fail "art-winand.patch does not apply to the pinned platform/art checkout"
git -C "${aosp_root}/art" apply "$patch_file"
patched_by_script=1

restore_patch() {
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
    if (( patched_by_script )); then
        git -C "${aosp_root}/art" apply --reverse "$patch_file" || \
            printf 'warning: failed to reverse art-winand.patch in %s\n' "${aosp_root}/art" >&2
        patched_by_script=0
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

export OVERRIDE_PRODUCT_EXTRA_VNDK_VERSIONS=" "
cd "$aosp_root"
source build/envsetup.sh
lunch "$winand_aosp_lunch_target"
ALLOW_MISSING_DEPENDENCIES=true TARGET_BUILD_UNBUNDLED=true \
    m -j"$jobs" libart dex2oat

product="${TARGET_PRODUCT:?lunch did not set TARGET_PRODUCT}"
product_out="${aosp_root}/out/target/product/${product}"
libart="${product_out}/apex/com.android.art/lib64/libart.so"
if [[ ! -f "$libart" ]]; then
    libart="${product_out}/system/apex/com.android.art/lib64/libart.so"
fi
# This is the Linux host tool run by Soong under WSL, not Android's target dex2oat64.
dex2oat="${aosp_root}/out/host/linux-x86/bin/dex2oat"
[[ -f "$libart" ]] || fail "Soong did not produce target ART library at ${libart}"
[[ -f "$dex2oat" ]] || fail "Soong did not produce host dex2oat at ${dex2oat}"

readelf -h "$libart" | grep -q 'Machine:.*X86-64' || fail "libart.so is not x86-64 ELF"
readelf -h "$dex2oat" | grep -q 'Machine:.*X86-64' || fail "dex2oat is not x86-64 ELF"
[[ -f "${aosp_root}/art/LICENSE" && -f "${aosp_root}/art/NOTICE" ]] || \
    fail "AOSP ART LICENSE and NOTICE files are required for the artifact"

mkdir -p "$output_dir"
install -m 0644 "$libart" "${output_dir}/libart.so"
install -m 0755 "$dex2oat" "${output_dir}/dex2oat"
install -m 0644 "${aosp_root}/art/LICENSE" "${output_dir}/AOSP-ART-LICENSE"
install -m 0644 "${aosp_root}/art/NOTICE" "${output_dir}/AOSP-ART-NOTICE"
patch_sha256="$(sha256sum "$patch_file" | cut -d ' ' -f 1)"
cat >"${output_dir}/BUILD-METADATA.txt" <<EOF
format=winand-art-prebuilts-v1
aosp_manifest_revision=${manifest_revision}
art_base_commit=${art_revision}
art_patch_sha256=${patch_sha256}
target_product=${product}
EOF
(cd "$output_dir" && sha256sum libart.so dex2oat > SHA256SUMS)

printf 'Patched ART artifacts written to %s\n' "$output_dir"
cat "${output_dir}/BUILD-METADATA.txt"
cat "${output_dir}/SHA256SUMS"
