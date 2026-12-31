#!/bin/sh
# IPLs a disk that autoinstall wrote on the microcode CSP the way a user does
# the next day: a new process loads the saved configuration and runs a plain
# `ipl`.  A disk does not record its CSP, so the configuration has to.
#
#   autoinstall-saved-ipl.sh <configuration>
#
# SIM36              the sim36 executable
# SIM36_IPL_SECONDS  how long the IPL sign-on may take (default 900; about two
#                    minutes on the development machine)
#
# The microcode CSP never parks, so `wait idle` does not work: the console is
# read every five seconds until the IPL sign-on is there.  No guest screen is
# printed.
set -u
config=${1:?usage: autoinstall-saved-ipl.sh <configuration>}
SIM36=${SIM36:-build/linux-make/sim36}
LIMIT=${SIM36_IPL_SECONDS:-900}
TMP=$(mktemp -d)
pid=
trap '[ -z "$pid" ] || kill "$pid" 2>/dev/null; rm -rf "$TMP"' EXIT
{
    echo "ipl"
    echo "show machine"
    waited=0
    while [ "$waited" -lt "$LIMIT" ]; do
        echo "wait 5"
        echo "show console screen"
        waited=$((waited + 5))
    done
    echo "quit"
} > "$TMP/ipl.sim"
start=$(date +%s)
"$SIM36" -c "$config" -s "$TMP/ipl.sim" > "$TMP/ipl.txt" 2>&1 &
pid=$!
signon=
while [ -z "$signon" ]; do
    running=yes
    kill -0 "$pid" 2>/dev/null || running=
    if grep -q "IPL SIGN ON" "$TMP/ipl.txt"; then signon=yes; fi
    [ -n "$running" ] || break
    [ -n "$signon" ] || sleep 2
done
seconds=$(( $(date +%s) - start ))
kill "$pid" 2>/dev/null
wait "$pid" 2>/dev/null
pid=
grep -e "machine model" -e "^ *csp type" "$TMP/ipl.txt"
if [ -z "$signon" ]; then
    echo "FAIL: a plain 'ipl' of the saved configuration did not reach the IPL sign-on (${seconds} s)"
    exit 1
fi
if ! grep -q "machine model 5362:" "$TMP/ipl.txt" || ! grep -q "^ *csp type  *microcode" "$TMP/ipl.txt"; then
    echo "FAIL: the saved configuration did not IPL a 5362 on the microcode CSP"
    exit 1
fi
echo "PASS: a plain 'ipl' of the saved configuration reaches the IPL sign-on in ${seconds} s"
