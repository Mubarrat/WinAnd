#!/usr/bin/env bash
set -Eeuo pipefail

script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
source "${script_dir}/aosp-projects.sh"

[[ "$winand_aosp_lunch_target" == "module_x86_64-trunk_staging-userdebug" ]]
grep -Fq 'android_x86_64_shared_apex36/unstripped/libart.so' "${script_dir}/build-art-wsl.sh"
grep -Fq $'\n    external/arm-optimized-routines\n' "${script_dir}/build-art-wsl.sh"
grep -Fq $'\n    external/llvm-libc\n' "${script_dir}/build-art-wsl.sh"
grep -Fq 'aosp_preserved_projects=(' "${script_dir}/build-art-wsl.sh"
grep -Fq $'\n    external/gwp_asan\n' "${script_dir}/build-art-wsl.sh"
grep -Fq $'\n    external/scudo\n' "${script_dir}/build-art-wsl.sh"
grep -Fq $'\n    system/libsysprop\n' "${script_dir}/build-art-wsl.sh"
grep -Fq $'\n    system/tools/sysprop\n' "${script_dir}/build-art-wsl.sh"
grep -Fq $'\n    frameworks/native\n' "${script_dir}/build-art-wsl.sh"
grep -Fq $'\n    system/libartpalette\n' "${script_dir}/build-art-wsl.sh"
grep -Fq $'\n    system/tools/hidl\n' "${script_dir}/build-art-wsl.sh"
grep -Fq $'\n    system/hardware/interfaces\n' "${script_dir}/build-art-wsl.sh"

repo_paths=$'art\nbuild/soong\nexternal/abseil-cpp\nexternal/cpu_features\nexternal/dlmalloc\nexternal/expat\nexternal/go-cmp\nexternal/golang-protobuf\nexternal/googletest\nexternal/lzma\nexternal/perfetto\nexternal/pogreb\nexternal/rust/android-crates-io\nexternal/rust/cxx\nexternal/sqlite\nexternal/starlark-go\nexternal/tinyxml2\nexternal/vixl\nexternal/zstd\nframeworks/libs/modules-utils\nframeworks/proto_logging\nlibcore\npackages/modules/StatsD\npackages/modules/common\nprebuilts/gcc/linux-x86/host/x86_64-linux-glibc2.17-4.8\nprebuilts/jdk/jdk25\nprebuilts/misc\nprebuilts/rust\nprebuilts/rust-toolchain/linux-x86\nprebuilts/siso\nprebuilts/tools\nsystem/apex\nsystem/core\nsystem/libprocinfo\nsystem/tools/aidl\nsystem/tools/xsdc\ntest/app_compat/csuite\ntoolchain/pgo-profiles'

winand_repo_list_contains_path art "$repo_paths"
repo_paths+=$'\nexternal/arm-optimized-routines'
winand_repo_list_contains_path external/arm-optimized-routines "$repo_paths"
winand_repo_list_contains_path external/abseil-cpp "$repo_paths"
winand_repo_list_contains_path external/cpu_features "$repo_paths"
winand_repo_list_contains_path external/dlmalloc "$repo_paths"
winand_repo_list_contains_path external/expat "$repo_paths"
winand_repo_list_contains_path external/perfetto "$repo_paths"
winand_repo_list_contains_path frameworks/libs/modules-utils "$repo_paths"
winand_repo_list_contains_path frameworks/proto_logging "$repo_paths"
winand_repo_list_contains_path external/zstd "$repo_paths"
winand_repo_list_contains_path external/golang-protobuf "$repo_paths"
winand_repo_list_contains_path external/lzma "$repo_paths"
winand_repo_list_contains_path external/go-cmp "$repo_paths"
winand_repo_list_contains_path external/googletest "$repo_paths"
winand_repo_list_contains_path external/pogreb "$repo_paths"
winand_repo_list_contains_path external/rust/android-crates-io "$repo_paths"
winand_repo_list_contains_path external/rust/cxx "$repo_paths"
winand_repo_list_contains_path external/starlark-go "$repo_paths"
winand_repo_list_contains_path external/sqlite "$repo_paths"
winand_repo_list_contains_path external/tinyxml2 "$repo_paths"
winand_repo_list_contains_path external/vixl "$repo_paths"
winand_repo_list_contains_path libcore "$repo_paths"
winand_repo_list_contains_path packages/modules/StatsD "$repo_paths"
winand_repo_list_contains_path packages/modules/common "$repo_paths"
winand_repo_list_contains_path prebuilts/jdk/jdk25 "$repo_paths"
winand_repo_list_contains_path prebuilts/misc "$repo_paths"
winand_repo_list_contains_path prebuilts/tools "$repo_paths"
winand_repo_list_contains_path prebuilts/gcc/linux-x86/host/x86_64-linux-glibc2.17-4.8 "$repo_paths"
winand_repo_list_contains_path system/core "$repo_paths"
winand_repo_list_contains_path system/apex "$repo_paths"
winand_repo_list_contains_path system/libprocinfo "$repo_paths"
winand_repo_list_contains_path toolchain/pgo-profiles "$repo_paths"
winand_repo_list_contains_path prebuilts/rust-toolchain/linux-x86 "$repo_paths"
winand_repo_list_contains_path prebuilts/rust "$repo_paths"
winand_repo_list_contains_path prebuilts/siso "$repo_paths"
winand_repo_list_contains_path system/tools/aidl "$repo_paths"
winand_repo_list_contains_path system/tools/xsdc "$repo_paths"
winand_repo_list_contains_path test/app_compat/csuite "$repo_paths"
if winand_repo_list_contains_path platform/art "$repo_paths"; then
    printf 'unexpected match for a path absent from repo list\n' >&2
    exit 1
fi

printf 'AOSP repo path-list checks passed\n'
