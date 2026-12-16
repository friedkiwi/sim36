#!/bin/sh
# End-to-end gate for the snusnu link: builds the snusnu QA concentrator from
# a snusnu checkout, runs it on 127.0.0.1:18081 (origin http://localhost:18081:
# its WebAuthn relying-party ID must be a domain, not an address), and has sim36_snusnu_probe
# connect as the Alice QA router, open a circuit to SNUSNU.PING, exchange
# XID3s, signal link ready and complete one APING conversation.  A second run
# idles past the 15-second read deadline before doing the same.
#
#   SNUSNU_DIR        snusnu checkout (default: a sibling ../snusnu)
#   SIM36_SNUSNU_PROBE  the probe binary (ctest sets it)
#   SNUSNU_QA_PORT    listen port (default 18081)
#
# Exits 77 (skipped) without Go or a snusnu checkout.  The QA token is a
# published fixture value (snusnu concentrator/QA.md); it is passed to the
# probe through a file, never on a command line.
set -eu

here=$(cd "$(dirname "$0")/.." && pwd)
snusnu=${SNUSNU_DIR:-$here/../snusnu}
port=${SNUSNU_QA_PORT:-18081}
probe=${SIM36_SNUSNU_PROBE:-}

if ! command -v go >/dev/null 2>&1; then
    echo "SKIP: Go is not installed"
    exit 77
fi
if [ ! -d "$snusnu/concentrator/cmd/snusnu-concentrator-qa" ]; then
    echo "SKIP: no snusnu checkout at $snusnu (set SNUSNU_DIR)"
    exit 77
fi
if [ -z "$probe" ] || [ ! -x "$probe" ]; then
    echo "FAIL: SIM36_SNUSNU_PROBE does not name the probe binary" >&2
    exit 1
fi

tmp=$(mktemp -d)
server=
cleanup() {
    if [ -n "$server" ]; then
        kill "$server" 2>/dev/null || true
        wait "$server" 2>/dev/null || true
    fi
    rm -rf "$tmp"
}
trap cleanup EXIT INT TERM

echo "building the QA concentrator from $snusnu"
(cd "$snusnu/concentrator" && go build -o "$tmp/snusnu-concentrator-qa" ./cmd/snusnu-concentrator-qa) \
    >"$tmp/build.log" 2>&1 || {
    # A sandbox without the module cache or network cannot build it: that is
    # an environment limit, not a link failure.
    cat "$tmp/build.log"
    echo "SKIP: the QA concentrator does not build here"
    exit 77
}

# Its fresh fixture database goes under $tmp too, and is removed with it.
(cd "$tmp" && export TMPDIR="$tmp" && exec "$tmp/snusnu-concentrator-qa" -listen "127.0.0.1:$port" -origin "http://localhost:$port") \
    >"$tmp/concentrator.log" 2>&1 &
server=$!
ready=0
for _ in $(seq 1 100); do
    if grep -q "QA database" "$tmp/concentrator.log" 2>/dev/null; then
        ready=1
        break
    fi
    kill -0 "$server" 2>/dev/null || break
    sleep 0.1
done
# The link retries a refused connection by itself, so a listener that comes
# up a moment after the log line is fine.
if [ "$ready" -ne 1 ] || ! kill -0 "$server" 2>/dev/null; then
    cat "$tmp/concentrator.log" >&2
    echo "FAIL: the QA concentrator did not start on 127.0.0.1:$port" >&2
    exit 1
fi

umask 077
printf '%s\n' "qa-alice-router-token-1234567890" >"$tmp/alice.token"
url="ws://127.0.0.1:$port/router/v1/ws"

run_probe() {
    label=$1
    shift
    echo "== $label"
    if ! "$probe" --url "$url" --token "file:$tmp/alice.token" --cp QAALICE.SIM36 "$@" >"$tmp/probe.log" 2>&1; then
        cat "$tmp/probe.log"
        echo "-- concentrator log" >&2
        cat "$tmp/concentrator.log" >&2
        echo "FAIL: $label" >&2
        exit 1
    fi
    cat "$tmp/probe.log"
    if grep -q "qa-alice-router-token" "$tmp/probe.log"; then
        echo "FAIL: the router token appeared in the probe output" >&2
        exit 1
    fi
    grep -q "probe: APING complete" "$tmp/probe.log"
}

run_probe "APING SNUSNU.PING"
run_probe "APING after 20 s idle" --idle-seconds 20

echo "snusnu QA gate passed"
