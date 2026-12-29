#!/bin/sh
# Documentation checks run by `make check-docs` (part of `make check`).
#
#   1. Every function declared in a header appears, in backticks, in
#      docs/interfaces.md.
#   2. Every relative link in the Markdown files points at a file that exists,
#      and a #fragment points at a heading that exists.
#
# Flows, diagrams and tables are not checked here; they are checked in review.

set -eu

interfaces=docs/interfaces.md
failed=0

if [ ! -f "$interfaces" ]; then
  printf '%s\n' "missing $interfaces" >&2
  exit 1
fi

# 1. Declared functions. Comment lines are skipped; a function name is a
#    lowercase identifier directly followed by "(".
for header in include/yaoci/*.h src/*.h; do
  names=$(grep -vE '^[[:space:]]*(/\*|\*|//)' "$header" |
    grep -oE '(^|[^A-Za-z0-9_])[a-z_][a-z0-9_]*\(' |
    sed -E 's/^[^a-z_]+//; s/\($//' | sort -u)
  for name in $names; do
    if ! grep -qF "\`$name\`" "$interfaces"; then
      printf '%s\n' "$header: \`$name\` is not documented in $interfaces" >&2
      failed=1
    fi
  done
done

# 2. Links. Print the anchors GitHub would generate for the headings of a file.
anchors() {
  grep -E '^#{1,6} ' "$1" | sed -E 's/^#+ +//' | tr 'A-Z' 'a-z' |
    sed -E 's/[^a-z0-9 _-]//g; s/ /-/g'
}

for file in README.md CONTRIBUTING.md CHANGELOG.md DOCKER_INTEGRATION_FIXES.md \
  docs/*.md; do
  [ -f "$file" ] || continue
  directory=$(dirname "$file")
  for link in $(grep -oE '\]\([^)[:space:]]+\)' "$file" | sed -E 's/^\]\(//; s/\)$//'); do
    case "$link" in
    http://* | https://* | mailto:*) continue ;;
    esac
    path=${link%%#*}
    fragment=
    case "$link" in
    *'#'*) fragment=${link#*#} ;;
    esac
    if [ -z "$path" ]; then
      target=$file
    else
      target=$directory/$path
    fi
    if [ ! -e "$target" ]; then
      printf '%s\n' "$file: broken link: $link" >&2
      failed=1
      continue
    fi
    case "$target" in
    *.md)
      if [ -n "$fragment" ] && ! anchors "$target" | grep -qxF "$fragment"; then
        printf '%s\n' "$file: no heading for anchor: $link" >&2
        failed=1
      fi
      ;;
    esac
  done
done

exit "$failed"
