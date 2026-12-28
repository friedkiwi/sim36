"""Stand-ins at the client's end of a TWX1 cable, for the gates."""

import os
import socket
import subprocess
import threading
import time

import sim36env
from s36signon import MAIN_MENU


class Terminal(object):
    """Display stations (tests/Twx1Terminal.cpp): twinax commands and nothing else."""

    def __init__(self, port, *addresses):
        exe = os.environ.get("SIM36_TWX1_TERMINAL",
                             os.path.join(os.path.dirname(sim36env.exe()), "sim36_twx1_terminal"))
        self.proc = subprocess.Popen([exe, str(port)] + [str(a) for a in addresses], stdin=subprocess.PIPE,
                                     stdout=subprocess.PIPE, stderr=subprocess.STDOUT, universal_newlines=True,
                                     bufsize=1)

    def __call__(self, line):
        """Do one command and return what it printed."""
        self.proc.stdin.write(line + "\n")
        self.proc.stdin.flush()
        printed = []
        for out in self.proc.stdout:
            if out.startswith("ok: "):
                return "".join(printed)
            printed.append(out)
            if out.startswith("FAIL: "):
                break
        raise AssertionError("%s\n%s" % (line, "".join(printed)))

    def rows(self):
        return self("screen").splitlines()

    def sign_on(self, emu, user, time_of_day="120000"):
        """From SIGN ON, or the console's IPL SIGN ON, to MAIN."""
        self("wait 60 SIGN ON")
        self("wait 20 User ID")
        # The worker that painted SIGN ON has to end before it is answered.
        emu.idle(30)
        self("settle 20 5")
        self("type " + user)
        if any(" Time " in row for row in self.rows()):
            # User menu, library, procedure, date, time.
            for _ in range(5):
                self("send Tab")
            self("type " + time_of_day)
        self("send Enter")
        deadline = time.monotonic() + 60
        while time.monotonic() < deadline:
            shown = "\n".join(self.rows())
            if MAIN_MENU in shown:
                return
            # A volume whose date was never set warns once.
            if "SYS-5519" in shown:
                emu.idle(30)
                self("send Enter")
                self("sleep 0.5")
            self("sleep 0.1")
        raise AssertionError("%s did not reach MAIN\n%s" % (user, shown))

    def close(self):
        self.proc.kill()
        self.proc.wait()


class Printer(threading.Thread):
    """A 5256 printer with one receive buffer.  `text()`: what it was sent."""

    IDENTIFICATION = 0x80

    def __init__(self, port, address):
        threading.Thread.__init__(self, daemon=True)
        self.address = address
        self.socket = socket.create_connection(("127.0.0.1", port), timeout=30)
        self.socket.sendall(b"TWX1\n")
        self.data = bytearray()
        self.mode_set = self.level = self.identify = False
        self.full = 0
        self.overrun = False
        self.start()

    def text(self):
        return bytes(self.data).decode("cp037")

    def _receive(self, count):
        got = b""
        while len(got) < count:
            piece = self.socket.recv(count - len(got))
            if not piece:
                raise EOFError
            got += piece
        return got

    def _answer(self, command, data):
        if command & 0x9F == 0x10:
            if command & 0x20:
                self.level = not self.level
            if not self.mode_set:
                return [0x0E]
            # The buffer is full for the two polls after each block.
            self.full = max(0, self.full - 1)
            return [int(self.level), 0x20 if self.full else 0x00]
        if command == 0x13:
            self.mode_set = True
        elif command == 0x0C:
            self.identify = True
        elif command == 0x00 and self.identify:
            self.identify = False
            return [self.IDENTIFICATION]
        elif command == 0x01:
            self.overrun = self.overrun or self.full > 0 or len(data) > 256
            self.data += bytes(data)
            self.full = 3
        return []

    def run(self):
        try:
            assert self._receive(5) == b"TWX1\n"
            while True:
                head = self._receive(3)
                frames = self._receive(2 * int.from_bytes(head[1:], "big"))
                answer = self._answer(frames[1], frames[3::2]) if frames[0] == self.address else []
                record = b"R" + len(answer).to_bytes(2, "big")
                for byte in answer:
                    record += bytes((self.address, byte))
                self.socket.sendall(record)
        except (EOFError, OSError):
            pass
