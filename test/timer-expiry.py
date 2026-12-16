#!/usr/bin/env python3
"""Exercise the real-time NutiTimer SLIH boundary: a guest timer expires once."""
import os
import subprocess
import tempfile
import threading
import time
import sys, os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import sim36env  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
VOLUME = sim36env.volume()

with tempfile.TemporaryDirectory(prefix="s36-timer-expiry-") as tmp:
    trb = os.path.join(tmp, "trb.bin")
    code = os.path.join(tmp, "code.bin")
    with open(trb, "wb") as stream:
        # The #CPTC 82 01 request, shortened to one 8.192-ms unit so the
        # regression need not wait for the live two/four-second intervals.
        stream.write(bytes.fromhex("82 01 00 00 00 00 00 01 00 00 00 00 00 00"))
    with open(code, "wb") as stream:
        stream.write(bytes.fromhex("F400500A2000"))

    process = subprocess.Popen(
        [sim36env.exe(), "-c",
         os.path.join(ROOT, "test", "advanced36-nolisten.sim")], cwd=ROOT,
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        text=True)
    lines = []
    registered = threading.Event()

    def drain():
        for line in iter(process.stdout.readline, ""):
            lines.append(line)
            if "operation 20 registered TRB" in line:
                registered.set()

    reader = threading.Thread(target=drain)
    reader.start()

    def send(command):
        process.stdin.write(command + "\n")
        process.stdin.flush()

    send("attach disk0 " + VOLUME + " ro")
    send("ipl pause")
    send("loadfile " + trb + " 0C00")
    send("loadfile " + code + " 1000")
    send("trace csp")
    send("set pxr2 00")
    send("set xr2 0C00")
    send("set iar 1000")
    send("step 1")
    if not registered.wait(3):
        process.kill()
        raise SystemExit("timer registration did not execute")
    send("timers")

    time.sleep(0.050)
    send("timers service")
    send("timers")
    send("quit")
    process.wait(timeout=10)
    reader.join(timeout=2)
    output = "".join(lines)

print(output, end="")

required = [
    "kept on queue 29 for the expiry",
    "one shot: nupostac, the kept element to the task",
    "control 82 -> nupostac(element",
    "to the complete event queue of task block 0F00 at tb+47",
    "serviced 1 due native timer callback(s)",
    "native timers: 0;",
]
for wanted in required:
    if wanted not in output:
        raise SystemExit("missing timer-expiry evidence: " + wanted)

# A guest entry is one shot: the expiry must not re-arm it.
if "nutimih" in output or "re-arm" in output:
    raise SystemExit("a guest timer entry was re-armed")
