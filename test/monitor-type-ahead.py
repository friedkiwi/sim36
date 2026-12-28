#!/usr/bin/env python3
"""Commands typed at the monitor while it is busy run, each in its turn.

While a command runs the terminal is in line mode and turns Enter into a line
feed; the line editor must take that as Enter.  The monitor runs on a
pseudo-terminal, and the commands are typed before it starts, so the terminal
is certain to have them in line mode.  No machine or media is needed.

Environment:
    SIM36  the sim36 executable (default build/linux/sim36)
"""
import os
import pty
import select
import sys
import tempfile
import time

TIMEOUT = 60
# Each is refused by name, which shows that it ran and ran alone.
COMMANDS = ['typed-ahead-one', 'typed-ahead-two', 'typed-ahead-three']


def main():
    sim = os.path.abspath(os.environ.get('SIM36', os.path.join('build', 'linux', 'sim36')))
    with tempfile.TemporaryDirectory(prefix='sim36-type-ahead-') as work:
        go, ready = os.pipe()
        pid, fd = pty.fork()
        if pid == 0:
            os.close(ready)
            os.read(go, 1)
            os.chdir(work)
            # The command history stays out of the user's own.
            os.environ.update(HOME=work, XDG_STATE_HOME=work, TERM='xterm')
            os.execv(sim, [sim])
        os.close(go)
        os.write(fd, b''.join(c.encode() + b'\r' for c in COMMANDS + ['quit']))
        os.write(ready, b'g')
        out, end, status = b'', time.monotonic() + TIMEOUT, None
        while time.monotonic() < end:
            if select.select([fd], [], [], 0.2)[0]:
                try:
                    data = os.read(fd, 65536)
                except OSError:
                    data = b''
                if data:
                    out += data
                    continue
            done, status = os.waitpid(pid, os.WNOHANG)
            if done:
                break
            status = None
        if status is None:
            os.kill(pid, 9)
            os.waitpid(pid, 0)
    text = out.decode('utf-8', errors='replace')
    refusals = [line for line in text.splitlines() if 'unknown command' in line]
    ok = status == 0 and len(refusals) == len(COMMANDS) and all(c in r for c, r in zip(COMMANDS, refusals))
    if not ok:
        print('FAIL: each typed-ahead command should run in its turn, then quit; exit %s, refusals %s' % (status, refusals))
        print(text)
        return 1
    print('monitor-type-ahead: %d commands typed ahead ran in turn' % len(COMMANDS))
    return 0


if __name__ == '__main__':
    sys.exit(main())
