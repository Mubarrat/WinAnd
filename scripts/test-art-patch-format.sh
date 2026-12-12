#!/usr/bin/env bash
set -Eeuo pipefail

script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
repo_root="$(cd -- "${script_dir}/.." && pwd -P)"
patch_file="${repo_root}/art-winand.patch"

patch_attributes="$(git -C "$repo_root" check-attr eol -- art-winand.patch)"
if [[ "$patch_attributes" != 'art-winand.patch: eol: lf' ]]; then
    printf 'art-winand.patch must have LF checkout line endings; found %s\n' \
        "$patch_attributes" >&2
    exit 1
fi

if LC_ALL=C grep -q $'\r' "$patch_file"; then
    printf 'art-winand.patch contains CR characters after checkout\n' >&2
    exit 1
fi
