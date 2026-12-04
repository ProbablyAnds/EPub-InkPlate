#!/usr/bin/env python3
"""Transfer a private HTTPS profile draft over USB for Test & save on the reader."""
import argparse
import getpass
from pathlib import Path
import re
import time
import warnings
from urllib.parse import urlsplit

from native_profile import load_native_profile


def send_draft(link, url: bytes, ca: bytes, peer: bytes = b""):
    protocol = b"RR-CA2" if peer else b"RR-CA1"
    deadline = time.monotonic() + 90
    while time.monotonic() < deadline:
        frame = re.fullmatch(protocol + rb" READY ([a-f0-9]{8})", link.read_until(b"\n", 1024).strip())
        if frame:
            nonce = frame.group(1)
            sizes = b" %d %d" % (len(url), len(ca))
            if peer:
                sizes += b" %d" % len(peer)
            link.write(protocol + b" " + nonce + sizes + b"\n" + url + ca + peer)
            link.flush()
            break
    else:
        raise ValueError("Reader did not request a profile.")
    deadline = time.monotonic() + 20
    while time.monotonic() < deadline:
        line = link.read_until(b"\n", 1024).strip()
        if line == protocol + b" RECEIVED " + nonce:
            return
        if line == protocol + b" FAILED " + nonce:
            break
    raise ValueError("Reader did not confirm the profile.")


def main():
    import serial

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True, help="registered reader serial path")
    parser.add_argument("--ca", type=Path, help="single PEM CA certificate; omit for built-in trust")
    parser.add_argument("--native-profile", type=Path,
                        help="private catalog JSON for the reader's Tailscale connection")
    args = parser.parse_args()
    peer = b""
    if args.native_profile:
        try:
            profile = load_native_profile(args.native_profile)
        except (OSError, ValueError):
            parser.error("could not read a valid private catalog profile")
        url, peer = profile.url.encode("ascii"), profile.peer.encode("ascii")
    else:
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
        which = "native catalog" if peer else "catalog"
        print(f"On the reader, open the {which} profile and choose Receive via USB.", flush=True)
        try:
            send_draft(link, url, ca, peer)
        except ValueError as error:
            raise SystemExit(str(error)) from None
        print("Draft received. Select Test & save on the reader.")


if __name__ == "__main__":
    main()
