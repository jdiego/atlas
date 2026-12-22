#!/usr/bin/env bash
# PostToolUse hook: formats only the lines of a C++ file that differ from HEAD.
# Formatting whole files would rewrite unrelated lines, because the committed
# formatting predates current clang-format versions.
# Exit 2 shows stderr to Claude; other non-zero codes only notify the user.
set -uo pipefail

file=$(jq -r '.tool_input.file_path // empty') || exit 1

case "$file" in
    *.cpp | *.hpp | *.h | *.cc | *.cxx | *.c) ;;
    *) exit 0 ;;
esac
[[ -f "$file" ]] || exit 0

# Only this repository and its worktrees. The index and diff commands below obey
# the git config of the checkout they run in, and another repository's config can
# name programs to execute.
common_dir() {
    git -C "$1" rev-parse --path-format=absolute --git-common-dir 2>/dev/null
}
project_git=$(common_dir "$(dirname "${BASH_SOURCE[0]}")") || exit 1
file_git=$(common_dir "$(dirname "$file")") || exit 0
[[ "$file_git" == "$project_git" ]] || exit 0

root=$(git -C "$(dirname "$file")" rev-parse --show-toplevel) || exit 1
[[ -f "$root/.clang-format" ]] || exit 0
cd "$root" || exit 1

if ! clang_format=$(command -v clang-format); then
    echo "clang-format not found; $file was not formatted" >&2
    exit 1
fi

# A file that git does not track yet has no old lines to preserve.
if ! git ls-files --error-unmatch -- "$file" >/dev/null 2>&1; then
    output=$("$clang_format" --style=file -i "$file" 2>&1) && exit 0
    printf 'clang-format failed on %s:\n%s\n' "$file" "$output" >&2
    exit 2
fi

# Homebrew's LLVM is keg-only, so git-clang-format may be missing from PATH.
if ! git_clang_format=$(command -v git-clang-format); then
    git_clang_format=$(dirname "$(realpath "$clang_format")")/git-clang-format
fi
if [[ ! -x "$git_clang_format" ]]; then
    echo "git-clang-format not found; $file was not formatted" >&2
    exit 1
fi

# --force: the edit being formatted is normally unstaged.
# Exit status 1 means that lines were reformatted, but also a Python crash.
output=$("$git_clang_format" --binary "$clang_format" --style file --force HEAD -- "$file" 2>&1)
status=$?
if ((status > 1)) || { ((status == 1)) && [[ "$output" != *"changed files:"* ]]; }; then
    printf 'git-clang-format failed on %s:\n%s\n' "$file" "$output" >&2
    exit 2
fi
exit 0
