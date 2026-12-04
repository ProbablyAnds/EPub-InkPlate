#!/usr/bin/env python3
"""Listen to an already-connected reader. Emit only allowlisted diagnostic fields."""
import argparse
import errno
import hashlib
import json
import os
import re
import select
import struct
import subprocess
import sys
import termios
import time
import zlib
from pathlib import Path


class FixtureFrames:
    """Decode only disposable, run-bound portrait scenes exported by the I6P."""

    width, height = 758, 1024
    passage_labels = frozenset(("download-source", "download-restored"))
    labels = frozenset(("book", "book-menu", "shelf", "find", "results", "busy-wait")) | passage_labels

    def __init__(self, output_dir, run_id, allowed_labels=None):
        if not re.fullmatch(r"[0-9a-f]{24}", run_id):
            raise ValueError("invalid fixture run ID")
        self.prefix = f"RRFRAME {run_id} ".encode()
        self.dest = Path(output_dir)
        self.allowed = self.labels if allowed_labels is None else self.labels.intersection(allowed_labels)
        self.saved = set()
        self.passage_bodies = {}
        self.label = None
        self.data = bytearray()
        self.sequence = 0

    def feed(self, raw):
        raw = raw.strip()
        if not raw.startswith(self.prefix):
            return False
        fields = raw[len(self.prefix):].split()
        if len(fields) == 4 and fields[0] == b"BEGIN":
            label = fields[1].decode("ascii")
            if label not in self.allowed or fields[2:] != [b"758", b"1024"] or self.label or label in self.saved:
                raise ValueError("unexpected fixture frame header")
            self.label, self.sequence, self.data = label, 0, bytearray()
        elif len(fields) == 3 and fields[0] == b"DATA" and self.label:
            if fields[1] != str(self.sequence).encode() or not re.fullmatch(rb"(?:[0-9a-f]{4}){1,104}", fields[2]):
                raise ValueError("invalid fixture frame chunk")
            pairs = bytes.fromhex(fields[2].decode())
            for count, value in zip(pairs[::2], pairs[1::2]):
                if not count or len(self.data) + count > self.width * self.height // 8:
                    raise ValueError("invalid fixture frame run length")
                self.data.extend(bytes([value]) * count)
            self.sequence += 1
        elif len(fields) == 2 and fields[0] == b"END" and self.label:
            if len(self.data) != self.width * self.height // 8 or fields[1] != f"{zlib.crc32(self.data):08x}".encode():
                raise ValueError("incomplete fixture frame or CRC mismatch")
            self.dest.mkdir(exist_ok=True, parents=True)
            png = self._portrait_png()
            with (self.dest / f"{self.label}.png").open("xb") as output:
                output.write(png)
            if self.label in self.passage_labels:
                # Same native column order and 64-pixel end exclusions as Screen::pageFingerprint().
                stride = self.height // 8
                body = b"".join(self.data[i+8:i+stride-8] for i in range(0, len(self.data), stride))
                fnv = 2166136261
                for value in body:
                    fnv = ((fnv ^ value) * 16777619) & 0xffffffff
                self.passage_bodies[self.label] = {"fnv1a": f"{fnv:08x}", "sha256": hashlib.sha256(body).hexdigest()}
            self.saved.add(self.label)
            self.label, self.data = None, bytearray()
        else:
            raise ValueError("unexpected fixture frame record")
        return True

    def _portrait_png(self):
        # Reverse the original panel's right-portrait addressing. The panel
        # stores black as a set bit, while grayscale PNG stores black as zero.
        stride = self.height // 8
        row_length = (self.width + 7) // 8 + 1  # includes PNG filter byte
        rows = bytearray(row_length * self.height)
        for y in range(self.height):
            line = y * row_length + 1
            mask = 0x80 >> (y % 8)
            start = stride - 1 - y // 8
            for x, value in enumerate(self.data[start::stride]):
                if not value & mask:
                    rows[line + x // 8] |= 0x80 >> (x % 8)

        def chunk(kind, data):
            return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

        header = struct.pack(">2I5B", self.width, self.height, 1, 0, 0, 0, 0)
        return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b"")


def diagnostic(line):
    overflow = re.search(rb"(?:stack overflow in task |Stack canary watchpoint triggered \()([\w-]{1,20})", line, re.I)
    if overflow:
        return {"event": "stack-overflow", "task": overflow[1].decode("ascii")}
    if match := re.search(rb"rst:(0x[0-9a-f]+) \(([A-Z_0-9]+)\)", line):
        return {"event": "rom-reset", "code": match[1].decode(), "cause": match[2].decode()}
    if match := re.search(rb"Guru Meditation Error: Core +([01]) panic'ed \(([A-Za-z0-9 _-]{1,64})\)", line):
        return {"event": "panic", "core": int(match[1]), "reason": match[2].decode()}
    if b"Backtrace:" in line:
        return {"event": "backtrace", "pc": [pc.decode() for pc in re.findall(rb"(0x[0-9a-fA-F]{8}):0x[0-9a-fA-F]{8}", line)][:32]}
    if b"Brownout detector was triggered" in line:
        return {"event": "brownout"}
    if b"Task watchdog got triggered" in line:
        return {"event": "task-watchdog"}
    if b"abort() was called at PC" in line:
        pos = re.search(rb"PC (0x[0-9a-fA-F]+)", line)
        return {"event": "abort", "pc": pos[1].decode() if pos else None}
    if match := re.search(rb"Platform startup failed:\s*(i2c-[a-z-]{1,28}|touch-driver|platform-[a-z-]{1,28})\b", line):
        return {"event": "platform-failure", "stage": match[1].decode()}
    if match := re.fullmatch(rb"RR-(I2C|ACK) (boot|settled|wire|display|battery|touch-fail) ([-\d]{1,10},[-\d]{1,10},[-\d]{1,10},[-\d]{1,10})", line.strip()):
        try:
            values = list(map(int, match[3].split(b",")))
        except ValueError:
            return None
        return {"event": match[1].decode().lower(), "stage": match[2].decode(), "args": values}
    if line.strip() == b"RR1 WAIT":
        return {"event": "app-start"}
    match = re.fullmatch(rb"RRTRACE ([a-z][a-z0-9-]{0,31}) ((?:-?[0-9]+,){0,9}-?[0-9]+)", line.strip())
    if match:
        return {"event": match[1].decode(), "args": list(map(int, match[2].split(b",")))}
    return None


def capture(fd, dest, duration, ready_fd=None):
    # The final device run passes its already-open descriptor so the bridge
    # remains continuously open as control passes from the runner to this reader.
    try:
        attr = termios.tcgetattr(fd)
        attr[0] = attr[1] = attr[3] = 0
        attr[2] = (attr[2] & ~(termios.CSIZE | termios.PARENB | termios.CSTOPB | termios.HUPCL)) | termios.CS8 | termios.CLOCAL | termios.CREAD
        attr[4] = attr[5] = termios.B115200
        termios.tcsetattr(fd, termios.TCSANOW, attr)
        start = time.monotonic()
        unrecognized = 0
        pending = b""
        with dest as output:
            def write(data):
                output.write(json.dumps({"elapsed_s": round(time.monotonic()-start, 3), **data})+"\n")
            write({"event": "listen-start", "pid": os.getpid()})
            if ready_fd is not None:
                os.write(ready_fd, b"1")
                os.close(ready_fd)
            while time.monotonic()-start < duration:
                if not select.select([fd], [], [], .5)[0]:
                    continue
                try:
                    data = os.read(fd, 8192)
                except OSError as e:
                    if e.errno in (errno.EAGAIN, errno.EINTR):
                        continue
                    raise
                if not data:
                    break
                lines = (pending + data).split(b"\n")
                pending = lines.pop()[-4096:]
                for line in lines:
                    event = diagnostic(line)
                    if event:
                        write(event)
                    else:
                        unrecognized += 1
            write({"event": "listen-end", "other_lines": unrecognized})
    finally:
        os.close(fd)

def start_review_listener(serial_fd, path):
    read_ready, write_ready = os.pipe()
    try:
        with Path(path).open("x", encoding="utf-8") as output:
            out_fd = output.fileno()
            child = subprocess.Popen(
                [sys.executable, str(Path(__file__).resolve()), "--fd", str(serial_fd),
                 "--out-fd", str(out_fd), "--ready-fd", str(write_ready), "--seconds", "43200"],
                pass_fds=(serial_fd, out_fd, write_ready), start_new_session=True,
                stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            os.close(write_ready)
            write_ready = None
            if not select.select([read_ready], [], [], 5)[0] or os.read(read_ready, 1) != b"1":
                child.terminate()
                child.wait(timeout=5)
                raise RuntimeError("review USB listener could not start")
            return child.pid
    finally:
        if write_ready is not None:
            os.close(write_ready)
        os.close(read_ready)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    input_group = parser.add_mutually_exclusive_group(required=True)
    input_group.add_argument("--port")
    input_group.add_argument("--fd", type=int)
    output_group = parser.add_mutually_exclusive_group(required=True)
    output_group.add_argument("--out", type=Path)
    output_group.add_argument("--out-fd", type=int)
    parser.add_argument("--ready-fd", type=int)
    parser.add_argument("--seconds", type=float, default=120)
    args = parser.parse_args()
    fd = os.open(args.port, os.O_RDONLY | os.O_NOCTTY | os.O_NONBLOCK) if args.port else args.fd
    output = args.out.open("x", encoding="utf-8", buffering=1) if args.out else os.fdopen(args.out_fd, "w", buffering=1)
    capture(fd, output, args.seconds, args.ready_fd)
