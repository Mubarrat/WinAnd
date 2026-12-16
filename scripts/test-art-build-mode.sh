#!/usr/bin/env bash
set -Eeuo pipefail

script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
build_script="${script_dir}/build-art-wsl.sh"

grep -Fq 'art_source_state="${WINAND_ART_SOURCE_STATE:-unpatched}"' "$build_script"
grep -Fq 'default_output_dir="${winand_root}/build/art-prebuilts-unpatched"' "$build_script"
grep -Fq 'default_output_dir="${winand_root}/build/art-prebuilts-wuge-runtime"' "$build_script"
grep -Fq 'wuge-runtime-adapter)' "$build_script"
! grep -Fq 'art-winand.patch' "$build_script"
grep -Fq 'if [[ "$art_source_state" == wuge-runtime-adapter ]]; then' "$build_script"
grep -Fq 'art_source_state=${art_source_state}' "$build_script"
grep -Fq "printf 'art_wuge_runtime_patch_sha256=%s\\n' \"\$patch_sha256\"" "$build_script"

if WINAND_ART_SOURCE_STATE=invalid bash "$build_script" >/dev/null 2>&1; then
    printf 'invalid ART source state unexpectedly succeeded\n' >&2
    exit 1
fi

printf 'ART source-state build mode checks passed\n'
