#!/usr/bin/env bash
set -Eeuo pipefail

script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
source "${script_dir}/aosp-projects.sh"

[[ "$winand_aosp_lunch_target" == "module_x86_64-trunk_staging-userdebug" ]]

repo_paths=$'art\nbuild/soong\nexternal/abseil-cpp\nexternal/cpu_features\nexternal/dlmalloc\nexternal/go-cmp\nexternal/golang-protobuf\nexternal/googletest\nexternal/lzma\nexternal/pogreb\nexternal/rust/android-crates-io\nexternal/rust/cxx\nexternal/sqlite\nexternal/starlark-go\nexternal/tinyxml2\nexternal/vixl\nexternal/zstd\nlibcore\nprebuilts/gcc/linux-x86/host/x86_64-linux-glibc2.17-4.8\nprebuilts/rust\nprebuilts/rust-toolchain/linux-x86\nprebuilts/siso\nsystem/core\nsystem/libprocinfo\nsystem/tools/aidl\nsystem/tools/xsdc\ntest/app_compat/csuite\ntoolchain/pgo-profiles'

winand_repo_list_contains_path art "$repo_paths"
winand_repo_list_contains_path external/abseil-cpp "$repo_paths"
winand_repo_list_contains_path external/cpu_features "$repo_paths"
winand_repo_list_contains_path external/dlmalloc "$repo_paths"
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
winand_repo_list_contains_path prebuilts/gcc/linux-x86/host/x86_64-linux-glibc2.17-4.8 "$repo_paths"
winand_repo_list_contains_path system/core "$repo_paths"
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
