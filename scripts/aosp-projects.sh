#!/usr/bin/env bash

# Keep ART target configuration independent of full GSI/device product package
# graphs. module_x86_64 is a 64-bit, Soong-only product in the pinned AOSP tree.
readonly winand_aosp_lunch_target="module_x86_64-trunk_staging-userdebug"

winand_repo_list_contains_path() {
    local expected_path="$1"
    local repo_paths="$2"
    local path

    while IFS= read -r path; do
        [[ "$path" == "$expected_path" ]] && return 0
    done <<<"$repo_paths"

    return 1
}
