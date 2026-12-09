#!/usr/bin/env bash
set -Eeuo pipefail

readonly manifest_revision="4d72de2fe043005a7b716283d562c4211bd9f02c"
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
    external/boringssl
    external/fmtlib
    external/icu
    external/libcap
    external/libcxx
    external/libcxxabi
    external/lz4
    external/libpng
    external/libxml2
    external/protobuf
    external/selinux
    external/zlib
    libnativehelper
    prebuilts/build-tools
    prebuilts/clang/host/linux-x86
    prebuilts/go/linux-x86
    prebuilts/jdk/jdk21
    prebuilts/r8
    prebuilts/sdk
    system/core
    system/libbase
    system/logging
    system/libziparchive
    system/unwinding
)
# system/tools/aidl is intentionally omitted: its unrelated AIDL dependency
# cycle is outside the libart/dex2oat target graph.

winand_root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)"
aosp_root="${WINAND_AOSP_ROOT:-${HOME}/src/aosp-winand}"
output_dir="${WINAND_ART_OUTPUT:-${winand_root}/build/art-prebuilts}"
cpu_jobs="$(nproc)"
memory_jobs="$(awk '/^MemTotal:/ { print int($2 / 1024 / 4096) }' /proc/meminfo)"
(( memory_jobs > 0 )) || memory_jobs=1
jobs="${WINAND_ART_JOBS:-$((cpu_jobs < memory_jobs ? cpu_jobs : memory_jobs))}"
patch_file="${winand_root}/art-winand.patch"
patched_by_script=0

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

mkdir -p "$(dirname -- "$aosp_root")"

if [[ ! -d "${aosp_root}/.repo" ]]; then
    mkdir -p "$aosp_root"
    (
        cd "$aosp_root"
        repo init -u https://android.googlesource.com/platform/manifest \
            -b "$manifest_revision" --depth=1
    )
fi

manifest_head="$(git -C "${aosp_root}/.repo/manifests" rev-parse HEAD 2>/dev/null || true)"
[[ "$manifest_head" == "$manifest_revision" ]] || \
    fail "AOSP manifest must be ${manifest_revision}; found ${manifest_head:-missing}. Use a fresh WINAND_AOSP_ROOT."

export WINAND_ART_ALLOWED_PROJECTS=" ${aosp_projects[*]} "
existing_projects="$(cd "$aosp_root" && repo list --path-only)"
unexpected_projects=""
while IFS= read -r project; do
    [[ -n "$project" ]] || continue
    case "$WINAND_ART_ALLOWED_PROJECTS" in
        *" $project "*) ;;
        *) unexpected_projects+="${project}, " ;;
    esac
done <<<"$existing_projects"
[[ -z "$unexpected_projects" ]] || fail \
    "WINAND_AOSP_ROOT contains projects outside the ART build subset (${unexpected_projects%, }). Use a fresh sparse root; the script will not delete your source."

printf 'Syncing %d pinned AOSP projects for libart and dex2oat at %s\n' \
    "${#aosp_projects[@]}" "$manifest_revision"
(
    cd "$aosp_root"
    repo sync -c --no-tags -j "$jobs" "${aosp_projects[@]}"
)
existing_projects="$(cd "$aosp_root" && repo list --path-only)"
for project in "${aosp_projects[@]}"; do
    case " $existing_projects " in
        *" $project "*) ;;
        *) fail "Sparse sync did not check out required AOSP project: ${project}" ;;
    esac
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
    if (( patched_by_script )); then
        git -C "${aosp_root}/art" apply --reverse "$patch_file" || \
            printf 'warning: failed to reverse art-winand.patch in %s\n' "${aosp_root}/art" >&2
    fi
}
trap restore_patch EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

export OVERRIDE_PRODUCT_EXTRA_VNDK_VERSIONS=" "
source "${aosp_root}/build/envsetup.sh"
lunch aosp_x86_64-trunk_staging-userdebug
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
