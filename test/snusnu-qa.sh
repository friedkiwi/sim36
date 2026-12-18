#!/bin/sh
# End-to-end gate for the snusnu link: builds the snusnu QA concentrator from
# a snusnu checkout (or takes one already built), runs it on 127.0.0.1 at a
# free port (origin http://localhost:<port>: its WebAuthn relying-party ID
# must be a domain, not an address), and has sim36_snusnu_probe connect as
# the Alice QA router, open a circuit to SNUSNU.PING, exchange XID3s, signal
# link ready and complete one APING conversation.  A second run idles past
# the 15-second read deadline before doing the same.
#
#   SNUSNU_DIR        snusnu checkout (default: a sibling ../snusnu)
#   SNUSNU_QA_CONCENTRATOR  a QA concentrator already built from it; then
#                     neither Go nor the checkout is needed (optional)
#   SIM36_SNUSNU_PROBE  the probe binary (ctest sets it)
#   SNUSNU_QA_PORT    listen port (default: a free port the gate picks)
#   PYTHON            Python 3 interpreter (ctest sets it; default python3)
#
# The gate runs on the host network (it is labelled `network`: building the
# concentrator may fetch Go modules, and a snap-packaged Go does not run in a
# private network namespace), so another suite may hold any fixed port.  The
# gate therefore takes a free port, and checks that its own concentrator is
# the one listening there.
#
# Exits 77 (skipped) without a QA concentrator (no prebuilt one, and no Go or
# snusnu checkout to build it) or without Python.  The QA token is a
# published fixture value (snusnu concentrator/QA.md); it is passed to the
# probe through a file, never on a command line.
set -eu

here=$(cd "$(dirname "$0")/.." && pwd)
snusnu=${SNUSNU_DIR:-$here/../snusnu}
probe=${SIM36_SNUSNU_PROBE:-}
py=${PYTHON:-python3}
prebuilt=${SNUSNU_QA_CONCENTRATOR:-}

if [ -n "$prebuilt" ] && [ ! -x "$prebuilt" ]; then
    echo "FAIL: SNUSNU_QA_CONCENTRATOR ($prebuilt) is not an executable" >&2
    exit 1
fi
if [ -z "$prebuilt" ]; then
    if ! command -v go >/dev/null 2>&1; then
        echo "SKIP: Go is not installed (SNUSNU_QA_CONCENTRATOR can name a built QA concentrator)"
        exit 77
    fi
    if [ ! -d "$snusnu/concentrator/cmd/snusnu-concentrator-qa" ]; then
        echo "SKIP: no snusnu checkout at $snusnu (set SNUSNU_DIR)"
        exit 77
    fi
fi
if ! "$py" -c 'import socket' >/dev/null 2>&1; then
    echo "SKIP: no Python 3 to pick a free port (set PYTHON)"
    exit 77
fi
if [ -z "$probe" ] || [ ! -x "$probe" ]; then
    echo "FAIL: SIM36_SNUSNU_PROBE does not name the probe binary" >&2
    exit 1
fi

free_port() {
    "$py" -c 'import socket; s = socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1])'
}
# Exit 0 once something accepts on 127.0.0.1:<port>.
accepts() {
    "$py" -c 'import socket, sys; socket.create_connection(("127.0.0.1", int(sys.argv[1])), 0.5).close()' "$1" 2>/dev/null
}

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

if [ -n "$prebuilt" ]; then
    echo "using the QA concentrator $prebuilt"
    cp "$prebuilt" "$tmp/snusnu-concentrator-qa"
else
    echo "building the QA concentrator from $snusnu"
    (cd "$snusnu/concentrator" && go build -o "$tmp/snusnu-concentrator-qa" ./cmd/snusnu-concentrator-qa) \
        >"$tmp/build.log" 2>&1 || {
        # A sandbox without the module cache or network cannot build it: that
        # is an environment limit, not a link failure.
        cat "$tmp/build.log"
        echo "SKIP: the QA concentrator does not build here"
        exit 77
    }
fi

# Our concentrator is running.  An exited one stays a zombie that kill -0
# still finds, so its log is read too: a failed listen is logged there.
server_alive() {
    kill -0 "$server" 2>/dev/null && ! grep -q 'listen tcp' "$tmp/concentrator.log"
}
# Start the concentrator; it is ours once it is alive and its port accepts.
# It sets up its database before it binds, and logs "QA accounts" just before
# the bind, so the port is only checked after that line: another server on
# the port accepts too.  A port taken between free_port and the bind makes it
# exit: take another.  Its fresh fixture database goes under $tmp too, and is
# removed with it.
for _ in 1 2 3; do
    port=${SNUSNU_QA_PORT:-$(free_port)}
    (cd "$tmp" && export TMPDIR="$tmp" && exec "$tmp/snusnu-concentrator-qa" -listen "127.0.0.1:$port" -origin "http://localhost:$port") \
        >"$tmp/concentrator.log" 2>&1 &
    server=$!
    for _ in $(seq 1 300); do
        server_alive || break
        if grep -q "QA accounts" "$tmp/concentrator.log" && accepts "$port"; then
            break
        fi
        sleep 0.1
    done
    # Another server on the port also accepts; ours then exits on the bind.
    sleep 0.5
    if server_alive && accepts "$port"; then
        break
    fi
    kill "$server" 2>/dev/null || true
    wait "$server" 2>/dev/null || true
    server=
    if [ -n "${SNUSNU_QA_PORT:-}" ]; then
        break
    fi
done
if [ -z "$server" ]; then
    cat "$tmp/concentrator.log" >&2
    echo "FAIL: the QA concentrator does not listen on 127.0.0.1:$port" >&2
    exit 1
fi
echo "the QA concentrator listens on 127.0.0.1:$port"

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
