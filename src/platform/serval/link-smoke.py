#!/usr/bin/env python3
# Copyright (c) 2026 Steven Gann
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.
"""serval-emu's debug link endpoint, without a Serval game (SERVAL.md).

Usage: link-smoke.py SERVAL_EMU

Listens on 127.0.0.1 as a debugger does, starts serval-emu headless (SDL's
dummy video and audio drivers) on a ROM made here that only loops (no agent,
no Nintendo logo: mGBA needs none), and checks the endpoint's own side of the
protocol (Serval Engine's docs/debug-link.md): its HELLO (kind 1, the token,
capabilities 7), READ_MEM and WRITE_MEM of any address, their errors,
MACHINE_PAUSE and MACHINE_RESUME, NO_AGENT for an agent's message (no agent
rang), UNSUPPORTED for an unknown request, the emulator's own messages as LOG,
and serval-emu running on when the debugger leaves. Serval Engine's CTest
svlink_emu_e2e checks the rest, with a game's agent. Exits 1 on a failure.
"""

import os
import socket
import struct
import subprocess
import sys
import tempfile
import time

HELLO, READ_MEM, WRITE_MEM, MACHINE_PAUSE, MACHINE_RESUME = 0x01, 0x02, 0x03, 0x04, 0x05
LOG, AGENT_INFO = 0x20, 0x40
REPLY, ERROR = 1, 2
TOKEN = "smoke-test-token-0123456789abcdef"


def rom():
    """512 bytes: `b .` at the entry point, a title and a game code, 0x96."""
    data = bytearray(0x200)
    data[0:4] = struct.pack("<I", 0xEAFFFFFE)
    data[0xA0:0xAC] = b"LINK SMOKE\0\0"
    data[0xAC:0xB0] = b"SVSM"
    data[0xB2] = 0x96
    return bytes(data)


def frame(type_, flags, seq, payload=b""):
    return struct.pack("<HBBH", 4 + len(payload), type_, flags, seq) + payload


def pack_str(text):
    return bytes([len(text)]) + text.encode("ascii")


class Debugger:
    def __init__(self, sock):
        self.sock = sock
        self.rfile = sock.makefile("rb")
        self.seq = 0
        self.events = []

    def read(self):
        head = self.rfile.read(2)
        if len(head) < 2:
            raise EOFError("serval-emu closed the connection")
        length = struct.unpack("<H", head)[0]
        body = self.rfile.read(length)
        type_, flags, seq = struct.unpack_from("<BBH", body)
        return type_, flags, seq, body[4:]

    def request(self, type_, payload=b""):
        """The reply's (flags, payload); events on the way are kept."""
        self.seq += 1
        self.sock.sendall(frame(type_, 0, self.seq, payload))
        while True:
            got_type, flags, seq, body = self.read()
            if seq == 0:
                self.events.append((got_type, body))
                continue
            check(seq == self.seq and got_type == type_ and flags & REPLY, f"the reply to 0x{type_:02X}")
            return flags, body

    def ok(self, type_, payload=b""):
        flags, body = self.request(type_, payload)
        check(not flags & ERROR, f"0x{type_:02X} failed: {body!r}")
        return body

    def error(self, type_, payload, code):
        flags, body = self.request(type_, payload)
        check(flags & ERROR and body[0] == code, f"0x{type_:02X} should fail with {code}: {flags} {body!r}")


def check(condition, what):
    if not condition:
        print(f"link-smoke: FAILED: {what}")
        sys.exit(1)


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    work = tempfile.mkdtemp(prefix="serval-link-smoke-")
    path = os.path.join(work, "smoke.gba")
    with open(path, "wb") as f:
        f.write(rom())
    listener = socket.create_server(("127.0.0.1", 0))
    port = listener.getsockname()[1]
    env = dict(os.environ, SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy")
    log = open(os.path.join(work, "serval-emu.log"), "wb")
    emu = subprocess.Popen([sys.argv[1], "--link", f"127.0.0.1:{port}", "--link-token", TOKEN, path],
                           env=env, stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT)
    try:
        listener.settimeout(30)
        sock, _ = listener.accept()
        sock.settimeout(30)
        sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        d = Debugger(sock)

        # The endpoint's HELLO: protocol 1.0, kind 1 (the fork), its version,
        # the token, capabilities 7 (raw memory, machine pause, logs).
        type_, flags, seq, body = d.read()
        check(type_ == HELLO and flags == 0 and seq == 0, "HELLO first, flags and seq 0")
        check(body[:3] == bytes([1, 0, 1]), f"protocol 1.0 from the fork: {body[:3]!r}")
        at = 3
        version = body[at + 1:at + 1 + body[at]].decode()
        at += 1 + body[at]
        token = body[at + 1:at + 1 + body[at]].decode()
        at += 1 + body[at]
        check(token == TOKEN, "the token")
        check(struct.unpack_from("<I", body, at)[0] == 7, "capabilities 7")
        print(f"link-smoke: HELLO from serval-emu {version}")
        sock.sendall(frame(HELLO, 0, 0, bytes([1, 0, 0]) + pack_str("link-smoke") + pack_str("")
                           + struct.pack("<I", 0)))

        # READ_MEM of the ROM, WRITE_MEM and READ_MEM of EWRAM.
        header = d.ok(READ_MEM, struct.pack("<IH", 0x080000A0, 16))
        check(header == b"LINK SMOKE\0\0SVSM", f"the ROM's header: {header!r}")
        d.ok(WRITE_MEM, struct.pack("<I", 0x02000100) + b"SVAL")
        check(d.ok(READ_MEM, struct.pack("<IH", 0x02000100, 4)) == b"SVAL", "EWRAM written and read")
        d.error(READ_MEM, struct.pack("<IH", 0x02000000, 0), 2)
        d.error(READ_MEM, struct.pack("<IH", 0x02000000, 1017), 2)
        d.error(READ_MEM, struct.pack("<IH", 0xFFFFFFF0, 32), 2)
        d.error(WRITE_MEM, struct.pack("<I", 0x04FFF804) + bytes(4), 8)  # the doorbell
        # No agent rang (no Serval game): its messages get NO_AGENT; an
        # unknown request of the endpoint's, UNSUPPORTED.
        d.error(AGENT_INFO, b"", 3)
        d.error(0x10, b"", 1)
        # The machine paused and resumed; memory answered meanwhile.
        d.ok(MACHINE_PAUSE)
        check(d.ok(READ_MEM, struct.pack("<IH", 0x02000100, 4)) == b"SVAL", "READ_MEM, paused")
        d.ok(MACHINE_RESUME)
        # The emulator's own messages as LOG (source 2): a patch of the BIOS,
        # which mGBA warns of.
        d.ok(WRITE_MEM, struct.pack("<I", 0) + b"\0")
        deadline = time.monotonic() + 10
        while not any(t == LOG for t, _ in d.events):
            check(time.monotonic() < deadline, "the emulator's warning as LOG")
            sock.settimeout(max(0.1, deadline - time.monotonic()))
            try:
                type_, _, _, body = d.read()
            except socket.timeout:
                continue
            d.events.append((type_, body))
        body = next(b for t, b in d.events if t == LOG)
        level, source = body[0], body[1]
        text = body[7:7 + body[6]].decode()
        check((level, source) == (1, 2) and "0x00000000" in text, f"LOG: {level} {source} {text!r}")
        print(f"link-smoke: LOG {text!r}")

        # The debugger leaving: serval-emu runs on.
        sock.shutdown(socket.SHUT_RDWR)
        sock.close()
        time.sleep(1)
        check(emu.poll() is None, "serval-emu still running after the debugger left")
        print("link-smoke: ok")
    finally:
        emu.terminate()
        try:
            emu.wait(10)
        except subprocess.TimeoutExpired:
            emu.kill()
        log.close()
        listener.close()


if __name__ == "__main__":
    main()
