#!/bin/sh
# Golden-transcript gate for the configuration surface.  Every
# test/config-*.sim and test/refused/*.sim runs through `sim36 -s` with
# test/transcript-base.sim as the startup file; the transcript, with host paths
# normalised, must equal the checked-in test/expected/config/<name>.txt.
#
# The expected files are SIM/36's own output for command files that attach no
# volume, so they hold no IBM data.  After a deliberate change to a message,
# regenerate them and review the diff:
#
#   SIM36=build/linux/sim36 sh test/config-transcripts.sh --update
#
# SIM36   the sim36 executable (default: build/linux/sim36)
set -u
here=$(cd "$(dirname "$0")/.." && pwd)
update=0
[ "${1:-}" = "--update" ] && update=1
SIM36=${SIM36:-$here/build/linux/sim36}
if [ ! -x "$SIM36" ] && [ ! -x "$SIM36.exe" ]; then
    echo "config-transcripts: no sim36 executable at $SIM36 (set SIM36)"
    exit 1
fi
expected=$here/test/expected/config
work=$(mktemp -d "${TMPDIR:-/tmp}/sim36-config-transcripts.XXXXXX")
trap 'rm -rf "$work"' EXIT HUP INT TERM

# The executable reports absolute paths in whatever form the host uses: a
# POSIX path, or on Windows a drive-letter path with either slash.  Every
# spelling of the test directory becomes "<test>".
roots=$here/test
if command -v cygpath >/dev/null 2>&1; then
    roots="$roots
$(cygpath -m "$here/test")
$(cygpath -w "$here/test")"
fi
sedscript=$work/normalise.sed
: >"$sedscript"
printf '%s\n' "$roots" | while IFS= read -r root; do
    [ -n "$root" ] || continue
    # Escape the characters sed treats specially in a pattern.
    pat=$(printf '%s' "$root" | sed -e 's/[]\/$*.^[]/\\&/g')
    printf 's/%s/<test>/g\n' "$pat" >>"$sedscript"
done
# Separators after the placeholder are a host detail too.
printf 's#<test>\\\\#<test>/#g\n' >>"$sedscript"
printf 's#<test>/refused\\\\#<test>/refused/#g\n' >>"$sedscript"

status=0
count=0
for file in "$here"/test/config-*.sim "$here"/test/refused/*.sim; do
    name=$(basename "$file" .sim)
    case "$file" in
        */refused/*) name=refused-$name ;;
        *) ;;
    esac
    dir=$(dirname "$file")
    (cd "$dir" && "$SIM36" -c "$here/test/transcript-base.sim" -s "$(basename "$file")" 2>&1; echo "exit=$?") \
        | tr -d '\r' | sed -f "$sedscript" >"$work/$name.txt"
    count=$((count + 1))
    if [ $update -eq 1 ]; then
        mkdir -p "$expected"
        cp "$work/$name.txt" "$expected/$name.txt"
        echo "updated    $name"
    elif [ ! -f "$expected/$name.txt" ]; then
        echo "MISSING    $name (no $expected/$name.txt; run with --update)"
        status=1
    # A Windows checkout may carry CRLF line ends; compare text, not ends.
    elif tr -d '\r' <"$expected/$name.txt" >"$work/$name.expected" &&
         diff -u "$work/$name.expected" "$work/$name.txt" >"$work/diff.txt"; then
        echo "identical  $name"
    else
        echo "DIFFERS    $name"
        cat "$work/diff.txt"
        status=1
    fi
done
[ $count -gt 0 ] || { echo "config-transcripts: no command files found"; status=1; }
exit $status
