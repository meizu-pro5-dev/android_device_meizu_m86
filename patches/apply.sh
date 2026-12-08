#!/usr/bin/env bash
# Apply minimal platform patches to a LineageOS / AOSP tree after repo sync.
# Usage: bash device/meizu/m86/patches/apply.sh [AOSP_TOP]
set -euo pipefail

TOP="$(cd "${1:-.}" && pwd)"
DIR="$(cd "$(dirname "$0")" && pwd)"

found=0
while IFS= read -r -d '' patch; do
    found=1
    rel="${patch#"$DIR"/}"
    proj="$TOP/$(dirname "$rel")"
    if [[ ! -d "$proj/.git" && ! -f "$proj/.git" ]]; then
        echo "apply.sh: $proj is not a git project" >&2
        exit 1
    fi
    subject="$(git mailinfo /dev/null /dev/null < "$patch" | sed -n 's/^Subject: //p')"
    if git -C "$proj" log -200 --format=%s | grep -qxF -- "$subject" ||
       git -C "$proj" apply --check --reverse "$patch" 2>/dev/null; then
        echo "skip  $rel (already applied)"
        continue
    fi
    echo "apply $rel"
    if ! git -C "$proj" am --3way "$patch"; then
        git -C "$proj" am --abort || true
        echo "apply.sh: $rel failed to apply" >&2
        exit 1
    fi
done < <(find "$DIR" -name '*.patch' -print0 | sort -z)

if [[ "$found" -eq 0 ]]; then
    echo "apply.sh: no patches present yet under $DIR"
fi
