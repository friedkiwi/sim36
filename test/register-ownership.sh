#!/bin/sh
# Register-ownership gate: only the owner code moves registers.
#
# The MSP's registers move to and from a request block in exactly one place,
# src/Processors/ControlStorage/As36LiveOwner.cpp, which tracks whose
# registers are live and checks every move against that.  This fails on a
# call of saveRegisters( or restoreRegisters( anywhere else under src/
# (comments do not count): a post, a wake or a transfer that reloads a
# block itself is how a running task gets rewound to its last request
# block.  Use switchContext, enterSavedContext or a supervisor-context
# boundary instead.
#
# usage: register-ownership.sh [ROOT]   (ROOT holds src/; default: the checkout)
#        register-ownership.sh --self-test
# The self-test runs the gate over test/register-ownership-fixture, whose
# src/ breaks the rule on purpose, and passes only when exactly the lines in
# its expected.txt are reported.
set -u
here=$(cd "$(dirname "$0")/.." && pwd)
if [ "${1:-}" = "--self-test" ]; then
    fixture=$here/test/register-ownership-fixture
    got=$(sh "$0" "$fixture" | sed -n 's/^  \([^ ]*\): .*/\1/p')
    want=$(tr -d '\r' < "$fixture/expected.txt")
    if [ "$got" != "$want" ]; then
        echo "register-ownership self-test: reported"
        printf '%s\n' "$got" | sed 's/^/  /'
        echo "expected"
        printf '%s\n' "$want" | sed 's/^/  /'
        exit 1
    fi
    echo "register-ownership self-test: the fixture's violations are reported, and nothing else"
    exit 0
fi
root=${1:-$here}
if [ ! -d "$root/src" ]; then
    echo "register-ownership: no src/ under $root"
    exit 1
fi

owner='src/Processors/ControlStorage/As36LiveOwner'
call='(^|[^A-Za-z0-9_])(saveRegisters|restoreRegisters)[[:space:]]*\('

# Line comments are dropped, and so are lines inside or opening a block
# comment; what remains is code.
hits=$(cd "$root" && grep -rnE "$call" src | tr -d '\r' |
    sed -e 's#//.*##' |
    grep -vE '^[^:]*:[0-9]+:[[:space:]]*(\*|/\*)' |
    grep -E "$call" |
    grep -vE "^${owner}\.(cpp|members\.inc)(\.txt)?:" |
    cut -d: -f1,2 | sort -t: -k1,1 -k2,2n -u)

if [ -n "$hits" ]; then
    echo "register-ownership: registers moved outside the owner code:"
    for at in $hits; do
        file=${at%%:*}
        line=${at#*:}
        printf '  %s: %s\n' "$at" "$(sed -n "${line}p" "$root/$file" | tr -d '\r' | sed 's/^[[:space:]]*//')"
    done
    echo "Move registers through ${owner}.cpp (switchContext, enterSavedContext, a supervisor-context boundary)."
    exit 1
fi
echo "register-ownership: saveRegisters/restoreRegisters are called only by the owner code"
exit 0
