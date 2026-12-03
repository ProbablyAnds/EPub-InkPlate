import itertools
from pathlib import Path
import struct
import sys
import tempfile
import unittest
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from reader_trace import FixtureFrames, diagnostic


class PhysicalDiagnostics(unittest.TestCase):
    def test_panic_task_and_sensitive_output(self):
        self.assertEqual(diagnostic(b"***ERROR*** A stack overflow in task GetEvent has been detected."),
                         {"event": "stack-overflow", "task": "GetEvent"})
        self.assertIsNone(diagnostic(b"some private book title or wireless password"))

    def test_startup_evidence_keeps_only_hardware_stage_and_numbers(self):
        self.assertEqual(diagnostic(b"E Platform startup failed: touch-driver"),
                         {"event": "platform-failure", "stage": "touch-driver"})
        self.assertEqual(diagnostic(b"RR-ACK touch-fail 1,0,0,0")["args"], [1, 0, 0, 0])
        self.assertIsNone(diagnostic(b"RR-ACK private-title 1,0,0,0"))
        self.assertIsNone(diagnostic(b"RR-ACK touch-fail 1,0,0,0 private-title"))

    def test_checked_frame_is_right_portrait_with_white_background(self):
        run = "1234567890ab" * 2
        prefix = f"RRFRAME {run} ".encode()
        with tempfile.TemporaryDirectory() as tmp:
            frames = FixtureFrames(tmp, run)
            self.assertFalse(frames.feed(b"RRFRAME different-run BEGIN book 758 1024"))
            frames.feed(prefix + b"BEGIN shelf 758 1024")
            native = bytearray(758 * 128)
            dots = {(0, 0), (24, 28), (355, 590), (757, 1023)}
            for x, y in dots:
                native[(x + 1) * 128 - 1 - y // 8] |= 0x80 >> (y % 8)
            pairs = bytearray()
            for value, group in itertools.groupby(native):
                size = sum(1 for _ in group)
                while size:
                    run_length = min(255, size)
                    pairs.extend((run_length, value))
                    size -= run_length
            for index, i in enumerate(range(0, len(pairs), 208)):
                frames.feed(prefix + f"DATA {index} {pairs[i:i+208].hex()}".encode())
            frames.feed(prefix + f"END {zlib.crc32(native):08x}".encode())
            self.assertEqual(frames.saved, {"shelf"})
            png = (Path(tmp) / "shelf.png").read_bytes()
            self.assertEqual(struct.unpack_from(">II", png, 16), (758, 1024))
            idat = png.index(b"IDAT")
            length = int.from_bytes(png[idat - 4:idat], "big")
            pixels = zlib.decompress(png[idat + 4:idat + 4 + length])
            for x, y in dots | {(1, 0), (24, 29), (356, 590), (756, 1023)}:
                is_black = not (pixels[y * 96 + 1 + x // 8] & (0x80 >> (x % 8)))
                self.assertEqual(is_black, (x, y) in dots)
