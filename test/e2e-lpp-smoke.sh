#!/bin/sh
# The licensed programs on an installed volume: `autoinstall check <release>`
# runs the checks `autoinstall --check` runs after an installation (SEU and
# RPG II compile and run a member; Query/36, IDDU, and where the release
# installs them BASIC, COBOL and DisplayWrite/36; see docs/autoinstall.md),
# on the gate's autoinstall volume, attached as an overlay.  The steps are
# the release definition's own (src/Install/Releases.cpp): this gate adds no
# second copy of them.
#
# Only SIM/36's progress lines are printed (no guest screens), except W1's
# screen when a check fails.
set -eu
cd "$(dirname "$0")/.."
. test/gate-common.sh
if [ "$SIM36_VOLUME_RELEASE" = licensed ]; then
  echo "SKIP: autoinstall check needs a volume autoinstall built (SIM36_GATE_RELEASES: ${SIM36_GATE_RELEASES:-none})"
  exit 77
fi
release=$SIM36_VOLUME_RELEASE
mkdir "$TMP/printer"
{
  echo "set terminal multiplex off"
  echo "attach disk0 $SIM36_VOLUME overlay"
  # The stations the release's SSP configuration names (the r5 fixture's
  # CNFIGSSP: displays at 0.1..0.6 and the system printer at 1.0); listings
  # print to text files nobody reads.
  if [ "$release" = r5 ]; then
    for n in 1 2 3 4 5 6; do echo "set station 0.$n role display"; done
    printer=1.0
  else
    printer=0.1
  fi
  echo "set station $printer role printer"
  echo "set station $printer output txtout $TMP/printer"
  echo "autoinstall check $release"
  echo "quit"
} > "$TMP/check.sim"
start=$(date +%s)
"$SIM36" -s "$TMP/check.sim" > "$TMP/out.txt" 2>&1 || true
seconds=$(( $(date +%s) - start ))
out=$(grep -e '^autoinstall' -e '^  ' "$TMP/out.txt" || true)
printf '%s\n' "$out"
echo "($release, ${seconds} s)"
check "the installed system signs on            " "autoinstall: signing on"
check "SEU enters the RPG II member              " "autoinstall: checking SEU"
check "RPG II compiles, loads and runs it        " "autoinstall: checking RPG II"
case $release in
  r5|r5.1|r3)
    check "Query/36 shows WORK WITH QUERIES          " "autoinstall: checking Query/36" ;;
esac
case $release in
  r5|r5.1|r4|r3)
    check "IDDU starts                               " "autoinstall: checking IDDU" ;;
esac
case $release in
  r5|r5.1)
    check "COBOL compiles, loads and runs a member   " "autoinstall: checking COBOL"
    check "DisplayWrite/36 opens a new document      " "autoinstall: checking DisplayWrite/36" ;;
  r3)
    check "COBOL compiles, loads and runs a member   " "autoinstall: checking COBOL"
    check "DisplayWrite/36 shows its documents       " "autoinstall: checking DisplayWrite/36" ;;
esac
case $release in
  r5.1)
    check "BASIC prints 6*7 and loads APING          " "autoinstall: checking BASIC" ;;
esac
check "every check passed and SSP stopped        " "autoinstall: check passed"
echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
