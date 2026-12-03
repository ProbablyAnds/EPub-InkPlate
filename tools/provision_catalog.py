#!/usr/bin/env python3
"""Transfer a private HTTPS profile draft over USB for Test & save on the reader."""
import argparse
import getpass
from pathlib import Path
import re
import time
import warnings
from urllib.parse import urlsplit

import serial


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True, help="registered reader serial path")
    parser.add_argument("--ca", type=Path, help="single PEM CA certificate; omit for built-in trust")
    args = parser.parse_args()
    with warnings.catch_warnings():
        warnings.simplefilter("error", getpass.GetPassWarning)
        try:
            url = getpass.getpass("Catalog HTTPS URL (hidden): ").encode("ascii")
        except getpass.GetPassWarning:
            parser.error("a local terminal with hidden input is required")
        except UnicodeEncodeError:
            parser.error("use a percent-encoded HTTPS URL")
    parsed = urlsplit(url)
    if parsed.scheme != b"https" or not parsed.hostname or parsed.username or len(url) > 768:
        parser.error("invalid catalog HTTPS URL")
    ca = args.ca.read_bytes() if args.ca else b""
    if len(ca) > 3072:
        parser.error("CA exceeds 3072 bytes")
    with serial.Serial(port=None, baudrate=115200, timeout=0.4, exclusive=True) as link:
        link.dtr = False
        link.rts = False
        link.port = args.port
        link.open()
        link.reset_input_buffer()
        print("On the reader, open Online, Catalog profile, then Receive via USB.", flush=True)
        deadline = time.monotonic() + 90
        while time.monotonic() < deadline:
            frame = re.fullmatch(rb"RR-CA1 READY ([a-f0-9]{8})", link.read_until(b"\n", 1024).strip())
            if frame:
                nonce = frame.group(1)
                link.write(b"RR-CA1 %s %d %d\n" % (nonce, len(url), len(ca)) + url + ca)
                link.flush()
                break
        else:
            raise SystemExit("Reader did not request a profile.")
        deadline = time.monotonic() + 20
        while time.monotonic() < deadline:
            line = link.read_until(b"\n", 1024).strip()
            if line == b"RR-CA1 RECEIVED " + nonce:
                print("Draft received. Select Test & save on the reader.")
                return
            if line == b"RR-CA1 FAILED " + nonce:
                break
        raise SystemExit("Reader did not confirm the profile.")


if __name__ == "__main__":
    main()
