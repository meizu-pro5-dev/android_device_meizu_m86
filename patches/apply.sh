#!/usr/bin/env bash
# Apply minimal Exynos 7420 / Meizu PRO 5 platform patches to a LineageOS 24.0
# (Android 17) source tree after repo sync.
#
# Usage:
#   bash device/meizu/m86/patches/apply.sh [--check] [AOSP_TOP]
#
# Each patch sits under patches/<project path>/ and is applied with `git am`
# so it becomes a local commit. Running the script again is idempotent: patches
# whose subject is already in recent commits or that reverse-apply cleanly are
# skipped. With --check, verifies every patch without modifying the tree.
set -euo pipefail

CHECK_ONLY=0
if [[ "${1:-}" == "--check" ]]; then
    CHECK_ONLY=1
    shift
fi

TOP="$(cd "${1:-.}" && pwd)"
DIR="$(cd "$(dirname "$0")" && pwd)"

# Ensure git am has a committer identity even on fresh build VMs.
GIT_IDENTITY_ARGS=()
if ! git config user.name >/dev/null 2>&1; then
    GIT_IDENTITY_ARGS+=(-c "user.name=m86-patch")
fi
if ! git config user.email >/dev/null 2>&1; then
    GIT_IDENTITY_ARGS+=(-c "user.email=m86@localhost")
fi

# Collect patches sorted by relative path.
patches=()
while IFS= read -r -d '' patch; do
    patches+=("$patch")
done < <(find "$DIR" -name '*.patch' -print0 | sort -z)

if [[ "${#patches[@]}" -eq 0 ]]; then
    echo "apply.sh: no patches present under $DIR"
    exit 0
fi

if [[ "$CHECK_ONLY" -eq 1 ]]; then
    # Group patches by project so multi-patch series (e.g. external/minigbm)
    # are checked cumulatively on a temporary copy without touching TOP.
    tmpdir="$(mktemp -d)"
    trap 'rm -rf "$tmpdir"' EXIT
    for patch in "${patches[@]}"; do
        rel="${patch#"$DIR"/}"
        proj_rel="$(dirname "$rel")"
        proj="$TOP/$proj_rel"
        if [[ ! -d "$proj/.git" && ! -f "$proj/.git" ]]; then
            echo "apply.sh: $proj is not a git project" >&2
            exit 1
        fi
        subject="$(git mailinfo /dev/null /dev/null < "$patch" | sed -n 's/^Subject: //p')"
        if { [[ -n "$subject" ]] && git -C "$proj" log -200 --format=%s | grep -qxF -- "$subject"; } ||
           git -C "$proj" apply --check --reverse "$patch" 2>/dev/null; then
            echo "check skip  $rel (already applied)"
            continue
        fi
        work="$tmpdir/$proj_rel"
        if [[ ! -d "$work" ]]; then
            mkdir -p "$work"
            git -C "$proj" archive HEAD | tar -x -C "$work"
            git -C "$work" init -q
            git -C "$work" add -A
            git -C "$work" "${GIT_IDENTITY_ARGS[@]}" commit -qm base
        fi
        if ! git -C "$work" apply --check "$patch" 2>/dev/null ||
           ! git -C "$work" "${GIT_IDENTITY_ARGS[@]}" am --3way "$patch" >/dev/null 2>&1; then
            git -C "$work" am --abort >/dev/null 2>&1 || true
            echo "check FAIL  $rel" >&2
            exit 1
        fi
        echo "check PASS  $rel"
    done
    exit 0
fi

for patch in "${patches[@]}"; do
    rel="${patch#"$DIR"/}"
    proj="$TOP/$(dirname "$rel")"
    if [[ ! -d "$proj/.git" && ! -f "$proj/.git" ]]; then
        echo "apply.sh: $proj is not a git project" >&2
        exit 1
    fi
    subject="$(git mailinfo /dev/null /dev/null < "$patch" | sed -n 's/^Subject: //p')"
    if { [[ -n "$subject" ]] && git -C "$proj" log -200 --format=%s | grep -qxF -- "$subject"; } ||
       git -C "$proj" apply --check --reverse "$patch" 2>/dev/null; then
        echo "skip  $rel (already applied)"
        continue
    fi
    echo "apply $rel"
    if ! git -C "$proj" "${GIT_IDENTITY_ARGS[@]}" am --3way "$patch"; then
        git -C "$proj" am --abort || true
        echo "apply.sh: $rel failed to apply" >&2
        exit 1
    fi
done
