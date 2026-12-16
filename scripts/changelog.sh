#!/bin/sh
# Gather changelog.d/*.md into a new CHANGELOG.md section and remove them.
#
#   scripts/changelog.sh <version> [--dry-run]
#
# The version must equal vcpkg.json's version-string.  Entries are grouped
# under ### Features, ### Fixes, ### Changes, ### Build and ### Testing, in
# that order and in fragment-name order within each heading.  --dry-run prints the section
# and changes nothing.
set -eu
here=$(cd "$(dirname "$0")/.." && pwd)
cd "$here"

[ $# -ge 1 ] || { echo "usage: scripts/changelog.sh <version> [--dry-run]" >&2; exit 2; }
version=$1
dry=0
[ "${2:-}" = "--dry-run" ] && dry=1

manifest=$(sed -n 's/^ *"version-string": *"\([^"]*\)".*/\1/p' vcpkg.json)
if [ "$version" != "$manifest" ]; then
    echo "changelog: version $version does not match vcpkg.json version-string $manifest" >&2
    exit 1
fi
if grep -q "^## $version\( \|$\)" CHANGELOG.md; then
    echo "changelog: CHANGELOG.md already has a $version section" >&2
    exit 1
fi

fragments=$(find changelog.d -maxdepth 1 -name '*.md' ! -name README.md | LC_ALL=C sort)
if [ -z "$fragments" ]; then
    echo "changelog: no fragments in changelog.d/" >&2
    exit 1
fi

work=$(mktemp -d "${TMPDIR:-/tmp}/sim36-changelog.XXXXXX")
trap 'rm -rf "$work"' EXIT HUP INT TERM

# Split every fragment's bullets by heading; refuse unknown headings and text
# outside a heading so nothing is silently dropped.
for f in $fragments; do
    awk -v file="$f" -v dir="$work" '
        /^### / {
            h = substr($0, 5)
            if (h != "Features" && h != "Fixes" && h != "Changes" && h != "Build" && h != "Testing") {
                printf "changelog: %s: unknown heading \"%s\"\n", file, h > "/dev/stderr"; bad = 1; exit
            }
            next
        }
        /^[[:space:]]*$/ { next }
        {
            if (h == "") {
                printf "changelog: %s: text before the first heading\n", file > "/dev/stderr"; bad = 1; exit
            }
            print >> (dir "/" h)
        }
        END { exit bad }' "$f"
done

{
    printf '## %s (%s)\n' "$version" "$(date -u +%Y-%m-%d)"
    for h in Features Fixes Changes Build Testing; do
        [ -s "$work/$h" ] || continue
        printf '\n### %s\n\n' "$h"
        cat "$work/$h"
    done
} > "$work/section"

if [ $dry -eq 1 ]; then
    cat "$work/section"
    exit 0
fi

# Insert the section after the Unreleased note, ahead of older releases.
awk -v section="$work/section" '
    !done && /^## / && !/^## Unreleased/ {
        while ((getline line < section) > 0) print line
        print ""
        done = 1
    }
    { print }
    END {
        if (!done) {
            print ""
            while ((getline line < section) > 0) print line
        }
    }' CHANGELOG.md > "$work/CHANGELOG.md"
cp "$work/CHANGELOG.md" CHANGELOG.md
for f in $fragments; do
    if git ls-files --error-unmatch "$f" >/dev/null 2>&1; then git rm -q "$f"; else rm -f "$f"; fi
done
echo "changelog: CHANGELOG.md gained the $version section; $(echo "$fragments" | wc -l | tr -d ' ') fragment(s) removed"
