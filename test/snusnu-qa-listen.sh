# Start a snusnu QA concentrator on a free loopback port and make sure the
# server listening there is this one.  Sourced by the gates that run one
# (snusnu-qa.sh, snusnu-s36-pair.sh, mlca-primary.sh); POSIX sh.
#
#   py              Python 3 interpreter (the caller sets it)
#   SNUSNU_QA_PORT  a fixed listen port (default: a free port, picked here)
#
#   qa_listen <binary> <dir> <log>
#       Starts <binary> in <dir> (its fresh fixture database goes there too:
#       TMPDIR=<dir>), logging to <log>.  On success it sets qa_pid and
#       qa_port and returns 0.  Otherwise nothing of ours is left running,
#       qa_pid is empty, and it returns 1 (<log> holds why).
#
# Readiness is checked in three steps, because a port that accepts is not
# enough: on the host network another server may hold it.
#   1. The concentrator sets up its database before it binds, and logs "QA
#      accounts" just before the bind; until then the port is not looked at.
#   2. The port accepts.
#   3. A moment later the process still runs and has logged no "listen tcp"
#      error: another server on the port accepts too, but ours exits on the
#      failed bind.  An exited one stays a zombie that kill -0 still finds,
#      which is why the log is read as well.
# A port taken between picking it and the bind makes it exit: up to three
# ports are tried (one, if SNUSNU_QA_PORT fixes it).

qa_pid=
qa_port=

qa_free_port() {
  "$py" -c 'import socket; s = socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1])'
}

# Exit 0 once something accepts on 127.0.0.1:<port>.
qa_accepts() {
  "$py" -c 'import socket, sys; socket.create_connection(("127.0.0.1", int(sys.argv[1])), 0.5).close()' "$1" 2>/dev/null
}

# The concentrator started by qa_listen is running and did not fail to bind.
qa_alive() {
  [ -n "$qa_pid" ] && kill -0 "$qa_pid" 2>/dev/null && ! grep -q 'listen tcp' "$qa_log"
}

qa_listen() {
  qa_bin=$1
  qa_dir=$2
  qa_log=$3
  for _ in 1 2 3; do
    qa_port=${SNUSNU_QA_PORT:-$(qa_free_port)}
    (cd "$qa_dir" && export TMPDIR="$qa_dir" &&
        exec "$qa_bin" -listen "127.0.0.1:$qa_port" -origin "http://localhost:$qa_port") \
        >"$qa_log" 2>&1 &
    qa_pid=$!
    for _ in $(seq 1 300); do
      qa_alive || break
      if grep -q "QA accounts" "$qa_log" && qa_accepts "$qa_port"; then
        break
      fi
      sleep 0.1
    done
    sleep 0.5
    if qa_alive && grep -q "QA accounts" "$qa_log" && qa_accepts "$qa_port"; then
      return 0
    fi
    kill "$qa_pid" 2>/dev/null || true
    wait "$qa_pid" 2>/dev/null || true
    qa_pid=
    [ -n "${SNUSNU_QA_PORT:-}" ] && break
  done
  return 1
}
