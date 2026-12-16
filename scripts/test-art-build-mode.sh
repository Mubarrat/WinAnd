#!/usr/bin/env bash
set -Eeuo pipefail

script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
build_script="${script_dir}/build-art-wsl.sh"

grep -Fq 'art_source_state="${WINAND_ART_SOURCE_STATE:-patched}"' "$build_script"
grep -Fq 'default_output_dir="${winand_root}/build/art-prebuilts"' "$build_script"
grep -Fq 'default_output_dir="${winand_root}/build/art-prebuilts-unpatched"' "$build_script"
grep -Fq 'if [[ "$art_source_state" == patched ]]; then' "$build_script"
grep -Fq 'if (( patched_by_script )); then' "$build_script"
grep -Fq 'art_source_state=${art_source_state}' "$build_script"
grep -Fq "printf 'art_patch_sha256=%s\\n' \"\$patch_sha256\"" "$build_script"

if WINAND_ART_SOURCE_STATE=invalid bash "$build_script" >/dev/null 2>&1; then
    printf 'invalid ART source state unexpectedly succeeded\n' >&2
    exit 1
fi

patch_apply_line="$(grep -nF 'git -C "${aosp_root}/art" apply "$patch_file"' "$build_script" | cut -d: -f1)"
patch_guard_line="$(grep -nF 'if [[ "$art_source_state" == patched ]]; then' "$build_script" | head -n1 | cut -d: -f1)"
[[ -n "$patch_apply_line" && -n "$patch_guard_line" && "$patch_guard_line" -lt "$patch_apply_line" ]]
patch_hash_line="$(grep -nF 'sha256sum "$patch_file"' "$build_script" | cut -d: -f1)"
metadata_guard_line="$(grep -nF 'if [[ "$art_source_state" == patched ]]; then' "$build_script" | tail -n1 | cut -d: -f1)"
[[ -n "$patch_hash_line" && -n "$metadata_guard_line" && "$metadata_guard_line" -lt "$patch_hash_line" ]]

printf 'ART source-state build mode checks passed\n'
