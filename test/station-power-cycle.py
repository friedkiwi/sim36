#!/usr/bin/env python3
"""A TN5250 client hanging up is the display being switched off, and the next
client on that station is the display being switched on again.

Four phases, one emulator each:
  1  per-station listener: SIGN ON, hang up, reconnect -> a fresh SIGN ON
  2  station multiplexer:  the same through the menu
  3  signed-on session:    sign on to MAIN, hang up, reconnect -> SIGN ON
                           (the session was terminated, not resumed)
  4  the monitor's own:    `reset station` switches a signed-on display off
                           and on under its client -> SIGN ON on the same
                           connection; `disconnect station` hangs up on it

On a volume fresh from autoinstall the system console's IPL sign-on is
answered first (test/s36signon.py): until it is, the other displays show
"IPL is in progress".
"""
import atexit
import os
import signal
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
os.chdir(os.path.join(HERE, ".."))
import sim36env  # noqa: E402
import s36signon  # noqa: E402
import tn5250drive as tn  # noqa: E402

VOLUME = sim36env.volume()
BASE = int(os.environ.get("S36_POWER_PORT", "4000"))   # 4000..4019 by default
out = []
def log(s=""): out.append(s)


# Every emulator this script starts is killed when the script ends, however it
# ends: an assertion, a timeout, Ctrl-C or ctest's SIGTERM must not leave a
# sim36 holding its ports for the next gate.
_spawned = []


def _reap():
    for p in _spawned:
        if p.poll() is None:
            p.kill()
            try:
                p.wait(timeout=10)
            except Exception:
                pass


atexit.register(_reap)
signal.signal(signal.SIGTERM, lambda *_: sys.exit(143))


def emulator():
    emu = s36signon.Emulator(argv=[sim36env.exe()])
    _spawned.append(emu.proc)
    return emu, emu.transcript


def send(proc, cmd, settle=0.3):
    proc.stdin.write(cmd + "\n"); proc.stdin.flush(); time.sleep(settle)


def wait_for(lines, needle, timeout, after=0):
    dl = time.monotonic() + timeout
    while time.monotonic() < dl:
        if any(needle in x for x in lines[after:]): return True
        time.sleep(0.2)
    return False


def soft(s, text, timeout):
    try:
        s.wait_for_text(text, timeout=timeout); return True
    except TimeoutError:
        return False


def machine(mux_port, station_port):
    emu, lines = emulator()
    proc = emu.proc
    send(proc, "attach disk0 %s overlay" % VOLUME)
    send(proc, "set station 0.0 role console")
    for n in (1, 2, 3):
        send(proc, "set station 0.%d role display" % n)
        send(proc, "set station 0.%d device-code 11" % n)
        send(proc, "set station 0.%d listen 127.0.0.1:%d" % (n, station_port + n))
    if mux_port:
        send(proc, "set terminal multiplex listen 127.0.0.1:%d" % mux_port)
        send(proc, "set terminal multiplex on")
    else:
        send(proc, "set terminal multiplex off")
    try:
        mark = emu.ipl(idle=180)
        emu.console_ipl_sign_on("OPER", after=mark)
    except TimeoutError as e:
        raise SystemExit("IPL never reached idle\n%s\n%s" % (e, "".join(lines)))
    send(proc, "trace ws")
    return proc, lines


def connect(name, mux_port, station_port):
    if mux_port:
        s = tn.Session(mux_port, name=name).connect(timeout=25)
        s.wait_for_invite(20)
        s.type_into("Connect to workstation", "0.1")
        s.press("Enter")
    else:
        s = tn.Session(station_port + 1, name=name).connect(timeout=25)   # W2 = 0.1
    return s


def finish(proc, lines, phase):
    send(proc, "show stations", 1.0)
    send(proc, "stop"); send(proc, "quit")
    proc.wait(timeout=30)
    log("=== phase %d monitor ===" % phase)
    log("".join(lines).rstrip())


def power_cycle(phase, mux_port, station_port, sign_on_first):
    proc, lines = machine(mux_port, station_port)
    c1 = connect("phase%d-first" % phase, mux_port, station_port)
    painted = soft(c1, "SIGN ON", 60)
    log("phase %d first client SIGN ON: %s" % (phase, "yes" if painted else "no"))
    if painted and sign_on_first:
        c1.type_into("User ID", "YVANJ")
        c1.press("Enter")
        at_main = soft(c1, "MAIN", 90)
        log("phase %d first client signed on to MAIN: %s" % (phase, "yes" if at_main else "no"))
    mark = len(lines)
    c1.close()
    powered_off = wait_for(lines, "display powered off", 20, after=mark)
    log("phase %d monitor reported the power-off: %s" % (phase, "yes" if powered_off else "no"))
    # Let the guest digest the failed operation before the terminal comes back.
    send(proc, "wait idle 30")
    wait_for(lines, "guest is idle after", 40, after=mark)
    c2 = connect("phase%d-second" % phase, mux_port, station_port)
    painted2 = soft(c2, "SIGN ON", 60)
    log("phase %d second client SIGN ON: %s" % (phase, "yes" if painted2 else "no"))
    log("phase %d second client sees MAIN instead: %s"
        % (phase, "yes" if c2.screen.contains("Main System/36") else "no"))
    if not painted2:
        log("=== phase %d second client screen (%d record(s)) ===" % (phase, len(c2.records)))
        log(c2.screen.render())
    if painted2:
        c2.press("Enter")
        try:
            c2.wait_for_change(timeout=30)
        except TimeoutError:
            pass
        log("phase %d second client's Enter was answered: %s"
            % (phase, "yes" if c2.screen.contains("SYS-5520") else "no"))
    c2.close()
    finish(proc, lines, phase)


def sign_on(client):
    try:
        client.type_into("User ID", "YVANJ")
    except LookupError:
        return False
    client.press("Enter")
    return soft(client, "MAIN", 90)


def monitor_commands(phase, mux_port, station_port):
    def report(what, ok):
        log("phase %d %s: %s" % (phase, what, "yes" if ok else "no"))
        if not ok: log(c.screen.render())
    proc, lines = machine(mux_port, station_port)
    c = connect("phase%d-first" % phase, mux_port, station_port)
    report("client SIGN ON", soft(c, "SIGN ON", 60))
    report("client signed on to MAIN", sign_on(c))
    send(proc, "show terminal", 1.0)
    # Twice: the second display power-on must find nothing left of the first.
    for n in (1, 2):
        mark = len(lines)
        send(proc, "reset station 0.1", 0)
        report("reset %d reached the guest" % n, wait_for(lines, "station 0.1: reset, display powered off", 20, after=mark))
        report("reset %d SIGN ON on the same connection" % n, soft(c, "SIGN ON", 60))
        report("reset %d signed on again" % n, sign_on(c))
    mark = len(lines)
    send(proc, "disconnect station 0.1", 0)
    report("disconnect powered the display off", wait_for(lines, "client gone, display powered off", 20, after=mark))
    c.close()
    send(proc, "wait idle 30")
    wait_for(lines, "guest is idle after", 40, after=mark)
    c = connect("phase%d-second" % phase, mux_port, station_port)
    report("second client SIGN ON", soft(c, "SIGN ON", 60))
    c.close()
    # The console is repainted, and loses only its client.
    c = tn.Session(mux_port, name="phase%d-console" % phase).connect(timeout=25)
    c.wait_for_invite(20)
    c.type_into("Connect to workstation", "0.0")
    c.press("Enter")
    c.wait_for_change(timeout=20)
    seen = len(c.records)
    send(proc, "reset station 0.0", 0)
    try:
        c.wait_for_change(timeout=20)
    except TimeoutError:
        pass
    report("console repainted", len(c.records) > seen)
    mark = len(lines)
    send(proc, "disconnect station 0.0", 1.0)
    report("console client disconnected", wait_for(lines, "station 0.0: client disconnected", 10, after=mark))
    report("console powered off", any("powered off" in x for x in lines[mark:]))
    c.close()
    finish(proc, lines, phase)


phases = os.environ.get("S36_POWER_PHASES", "1234")
if "1" in phases: power_cycle(1, 0, BASE, False)
if "2" in phases: power_cycle(2, BASE + 10, BASE + 10, False)
if "3" in phases: power_cycle(3, 0, BASE + 5, True)
if "4" in phases: monitor_commands(4, BASE + 15, BASE + 15)
print("\n".join(out))
