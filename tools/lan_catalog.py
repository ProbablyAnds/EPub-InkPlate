#!/usr/bin/env python3
"""A temporary, read-only HTTPS OPDS fixture. Bind explicitly to one LAN address."""
import argparse
import contextlib
import fcntl
import hashlib
import io
import ipaddress
import json
import os
from pathlib import Path
import re
import socket
import ssl
import struct
import subprocess
import tempfile
import threading
import time
import zipfile
from dataclasses import dataclass, field
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlsplit

PREFIX = "/rr-fixture/catalog/"
SOURCE = Path(__file__).resolve().parents[1] / "test/fixtures/minimal.epub"
ATOM = "http://www.w3.org/2005/Atom"
ACQ = "http://opds-spec.org/acquisition"
SLOW_SHELF_SECONDS = 3.5


def online_feed(path, nonce):
    """The UI fixture has two libraries, two books and two advertised EPUB editions."""
    if not re.fullmatch(r"[0-9a-f]{24}", nonce):
        raise ValueError("invalid UI fixture nonce")

    def folder(identifier, title, href):
        return (f'<entry><id>{identifier}</id><title>{title}</title><link rel="subsection" '
                f'type="application/atom+xml" href="{href}?run={nonce}"/></entry>')

    def edition(identifier, title, author):
        return (f'<entry><id>urn:ribbit:lan:{identifier}</id><title>{title}</title><author><name>{author}</name></author>'
                f'<link rel="{ACQ}" type="application/pdf" href="unsupported.pdf"/>'
                f'<link rel="{ACQ}" type="application/epub+zip" href="../files/{identifier}"/></entry>')

    reading = edition("a", "Reading edition", "Aster Reed")
    feeds = {
        "root": ("root", "Kavita", folder("recent", "Recently Added", "recent") +
                 folder("allLibraries", "All Libraries", "libraries")),
        "libraries": ("libraries", "All Libraries", folder("library-Other library", "Other library", "other") +
                      folder("library-Pond stories", "Pond stories", "pond")),
        "other": ("library-Other library", "Other library", ""),
        "recent": ("recent", "Recently Added", ""),
        "pond": ("library-Pond stories", "Pond stories", folder("series-123", "Quiet Water", "quiet") +
                 folder("series-456", "Lantern Pond", "editions")),
        "quiet": ("series-123", "Quiet Water", reading),
        "editions": ("series-456", "Lantern Pond", reading + edition("b", "Illustrated edition", "Willow Pike")),
    }
    identifier, title, entries = feeds[path]
    return (f'<feed xmlns="{ATOM}"><id>{identifier}</id><title>{title}</title>'
            '<author><name>Kavita</name><uri>https://www.kavitareader.com</uri></author>' + entries + '</feed>').encode()


def book(author):
    target = io.BytesIO()
    with zipfile.ZipFile(SOURCE) as original, zipfile.ZipFile(target, "w") as output:
        for info in original.infolist():
            data = original.read(info)
            if info.filename.endswith(".opf"):
                data = data.replace(b"Test Book Title", b"Lantern Pond").replace(b"Test Author", author.encode())
            output.writestr(info, data)
    return target.getvalue()


@dataclass
class Fixture:
    url: str
    ca_pem: str
    sha256: str
    interface: str | None = None
    interfaces: list[str] = field(default_factory=list)


def upload_interface(fixture, state_dir=None):
    allowed = getattr(fixture, "interfaces", None) or []
    chosen = getattr(fixture, "interface", None)
    if len(allowed) > 1 and state_dir is not None:
        status = json.loads((Path(state_dir) / "stats.json").read_text())
        chosen = status.get("last_get_interface")
    if allowed and (chosen is not None or state_dir is not None) and chosen not in allowed:
        raise ValueError("no successful HTTPS request on a configured reader interface")
    return chosen


def interface_ipv4(name):
    socket.if_nametoindex(name)
    request = struct.pack("256s", os.fsencode(name))
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        def address(ioctl):
            return socket.inet_ntoa(fcntl.ioctl(sock.fileno(), ioctl, request)[20:24])
        return ipaddress.IPv4Interface((address(0x8915), address(0x891b)))


def upload_routes(fixture, reader, state_dir=None):
    catalog = ipaddress.IPv4Address(urlsplit(fixture.url).hostname)
    preferred = upload_interface(fixture, state_dir)
    names = list(dict.fromkeys(([preferred] if preferred else []) + (getattr(fixture, "interfaces", None) or [])))
    if not names:
        # A legacy single-address fixture authorizes only the NIC owning its IP.
        for _, name in socket.if_nameindex():
            try:
                if interface_ipv4(name).ip == catalog:
                    names.append(name)
                    break
            except OSError:
                continue
    routes = []
    for name in names:
        if not isinstance(name, str) or not name or len(os.fsencode(name)) > 15 or "\0" in name:
            raise ValueError("invalid configured interface")
        iface = interface_ipv4(name)
        if catalog in iface.network and reader in iface.network and reader not in (
                iface.ip, iface.network.network_address, iface.network.broadcast_address):
            routes.append((name, str(iface.ip)))
    if not routes:
        raise ValueError("reader and fixture need a directly attached subnet")
    return routes


class Server(ThreadingHTTPServer):
    daemon_threads = False

    def process_request_thread(self, sock, address):
        # Accept subsequent connections while a previous peer finishes its
        # handshake or times out after a simulated interruption.
        self.bump("tcp")
        sock.settimeout(15)
        started = time.monotonic()
        try:
            secured = self.context.wrap_socket(sock, server_side=True)
        except OSError as error:
            sock.close()
            self.bump("tls_failed")
            reason = getattr(error, "reason", "")
            if isinstance(error, TimeoutError): category = "timeout"
            elif reason in ("NO_SHARED_CIPHER", "NO_SUITABLE_SIGNATURE_ALGORITHM", "UNSUPPORTED_PROTOCOL",
                            "TLSV1_ALERT_UNKNOWN_CA", "SSLV3_ALERT_BAD_CERTIFICATE", "UNEXPECTED_EOF_WHILE_READING",
                            "WRONG_VERSION_NUMBER", "SSLV3_ALERT_HANDSHAKE_FAILURE"): category = reason.lower()
            else: category = "other"
            self.bump("failure_" + category)
            self.bump("failed_after_5s" if time.monotonic() - started >= 5 else "failed_before_5s")
            return
        self.bump("tls")
        super().process_request_thread(secured, address)

    def handle_error(self, request, client_address):
        # Cancellation and truncated transfers intentionally close client sockets.
        pass


@contextlib.contextmanager
def serve(bind_ip, workdir, interface=None):
    ip = ipaddress.IPv4Address(bind_ip)
    lans = [ipaddress.IPv4Network(n) for n in ("10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16", "127.0.0.0/8")]
    if not any(ip in net for net in lans):
        raise ValueError("bind a LAN or loopback address")
    interfaces = [interface] if isinstance(interface, str) else list(interface or [])
    if len(interfaces) > 2 or len(set(interfaces)) != len(interfaces):
        raise ValueError("specify up to two distinct LAN interfaces")
    if any(ip not in interface_ipv4(nic).network for nic in interfaces):
        raise ValueError("each selected interface must have the advertised address on its subnet")
    workdir = Path(workdir)
    workdir.mkdir(mode=0o700, parents=True, exist_ok=True)
    books = [book("Aster Reed"), book("Willow Pike")]
    with tempfile.TemporaryDirectory(dir=workdir) as tmp:
        tmp = Path(tmp)

        def openssl(*args):
            subprocess.run(["openssl", *args], cwd=tmp, check=True, stdin=subprocess.DEVNULL,
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

        openssl("req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256", "-nodes",
                "-keyout", "ca.key", "-out", "ca.pem", "-days", "3", "-subj", "/CN=Ribbit local fixture authority",
                "-addext", "basicConstraints=critical,CA:TRUE", "-addext", "keyUsage=critical,keyCertSign")
        openssl("req", "-new", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256", "-nodes",
                "-keyout", "server.key", "-out", "server.csr", "-subj", f"/CN={ip}")
        (tmp / "extensions").write_text(f"subjectAltName=IP:{ip},DNS:{ip}\nkeyUsage=digitalSignature\nextendedKeyUsage=serverAuth\nbasicConstraints=CA:FALSE\n")
        openssl("x509", "-req", "-in", "server.csr", "-CA", "ca.pem", "-CAkey", "ca.key",
                "-CAcreateserial", "-days", "2", "-out", "server.pem", "-extfile", "extensions")

        def response_xml(content):
            return f'<feed xmlns="{ATOM}"><title>RibbitReader LAN catalog</title>{content}</feed>'.encode()

        def entry(suffix, author, target):
            return (f'<entry><id>urn:ribbit:lan:{suffix}</id><title>Lantern Pond</title>'
                    f'<author><name>{author}</name></author><link rel="{ACQ}" type="application/pdf" href="sample.pdf"/>'
                    f'<link rel="{ACQ}/sample" type="application/epub+zip" href="sample.epub"/>'
                    f'<link rel="{ACQ}" type="application/epub+zip" href="{target}"/></entry>')

        class Handler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def end_headers(self):
                # The device opens one bounded connection per resource.
                self.send_header("Connection", "close")
                self.close_connection = True
                super().end_headers()

            def log_message(self, *_):
                pass

            def do_GET(self):
                self.server.bump("get")
                if not self.path.startswith(PREFIX):
                    return self.send_error(404)
                path = self.path[len(PREFIX):]
                kind, chunks, cut = "application/xml; charset=utf-8", False, False
                delay_body = False
                if path.startswith("ui/"):
                    ui = re.fullmatch(r"ui/(root|libraries|other|recent|pond|quiet|editions)\?run=([a-f0-9]{24})", path)
                    if not ui:
                        return self.send_error(404)
                    route, nonce = ui.groups()
                    attempt = self.server.bump("ui_" + route, nonce)
                    if not attempt:
                        return self.send_error(429)
                    if route == "other" and attempt == 1:
                        self.server.bump("ui_retry_required", nonce)
                        return self.send_error(503)
                    delay_body = route == "libraries" and attempt == 1
                    data = online_feed(route, nonce)
                elif path == "root":
                    data = response_xml('<entry xml:base="shelves/"><id>urn:ribbit:shelf</id><title>Pond stories</title>'
                                        '<link type="application/atom+xml" rel="subsection" href="pond"/></entry>')
                elif path == "shelves/pond":
                    data = response_xml(entry("a", "Aster Reed", "../files/a") + entry("b", "Willow Pike", "../files/b")
                                        + '<link rel="next" type="application/atom+xml" href="extras"/>')
                elif path == "shelves/extras":
                    data = response_xml(entry("b", "Interrupted response", "../files/short")
                                        + entry("denied", "Unavailable", "../files/denied")
                                        + entry("bad", "Corrupt volume", "../files/bad"))
                elif path in ("files/a", "files/b", "files/short", "files/bad"):
                    kind = "application/epub+zip"
                    data = books[1 if path == "files/b" else 0]
                    cut = path == "files/short"
                    chunks = path == "files/b"
                    if path == "files/bad":
                        data = b"Invalid EPUB"
                elif path in ("bad-xml", "html", "opds2"):
                    kind, data = {"bad-xml": ("application/xml", b"<feed"),
                                  "html": ("text/html", b"<html><body>Sign in</body></html>"),
                                  "opds2": ("application/opds+json", b'{"metadata":{}}')}[path]
                elif path == "files/denied":
                    return self.send_error(403)
                elif path in ("hostile", "redirect"):
                    self.send_response(302)
                    self.send_header("Location", "https://invalid.example/" if path == "hostile" else "root")
                    self.send_header("Content-Length", "0")
                    self.end_headers()
                    return
                else:
                    return self.send_error(404)
                self.send_response(200)
                self.send_header("Content-Type", kind)
                if chunks:
                    self.send_header("Transfer-Encoding", "chunked")
                else:
                    self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                if delay_body:
                    # Deliver the beginning of the real XML so an HTTPS client
                    # is waiting on the body for longer than the shelf dwell.
                    self.wfile.write(data[:16])
                    self.wfile.flush()
                    started = time.monotonic_ns()
                    time.sleep(SLOW_SHELF_SECONDS)
                    elapsed_ms = (time.monotonic_ns() - started) // 1_000_000
                    self.server.bump("ui_slow_body", nonce, elapsed_ms)
                    data = data[16:]
                if chunks:
                    for i in range(0, len(data), 401):
                        block = data[i:i + 401]
                        self.wfile.write(f"{len(block):x}\r\n".encode() + block + b"\r\n")
                    self.wfile.write(b"0\r\n\r\n")
                else:
                    self.wfile.write(data[:len(data) // 2] if cut else data)

        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        # Match the pinned classic ESP32 TLS capabilities explicitly.
        context.minimum_version = context.maximum_version = ssl.TLSVersion.TLSv1_2
        context.set_ciphers("ECDHE-ECDSA-AES128-GCM-SHA256")
        context.set_ecdh_curve("prime256v1")
        context.load_cert_chain(tmp / "server.pem", tmp / "server.key")
        counts = dict.fromkeys(("tcp", "tls", "tls_failed", "get"), 0)
        counts["by_interface"] = {nic: {} for nic in interfaces}
        lock = threading.Lock()
        def bump(key, nic, nonce=None, elapsed_ms=None):
            with lock:
                attempt = 0
                if nonce is not None:
                    runs = counts.setdefault("ui_runs", {})
                    if nonce not in runs and len(runs) >= 256:
                        return 0
                    run = runs.setdefault(nonce, {})
                    attempt = min(run.get(key, 0) + 1, 2**31-1)
                    run[key] = attempt
                    if elapsed_ms is not None:
                        run["body_delay_ms"] = elapsed_ms
                counts[key] = min(counts.get(key, 0) + 1, 2**31-1)
                if nic in interfaces:
                    individual = counts["by_interface"][nic]
                    individual[key] = min(individual.get(key, 0) + 1, 2**31-1)
                    if key == "get":
                        counts["last_get_interface"] = nic
                        fixture.interface = nic
                temp = tmp / "stats.new"
                temp.write_text(json.dumps(counts))
                os.replace(temp, workdir / "stats.json")
                return attempt
        def handshake_message(connection, direction, _version, content, message, _data):
            if content.name == "HANDSHAKE" and message.name in (
                    "CLIENT_HELLO", "SERVER_HELLO", "CLIENT_KEY_EXCHANGE", "FINISHED"):
                nic = None
                if interfaces:
                    nic = os.fsdecode(connection.getsockopt(socket.SOL_SOCKET, socket.SO_BINDTODEVICE, 16).rstrip(b"\0"))
                bump(direction + "_" + message.name.lower(), nic)
        context._msg_callback = handshake_message
        with (workdir / "stats.json").open("x") as stats:
            json.dump(counts, stats)
        with contextlib.ExitStack() as resources:
            listeners = []
            port = 0
            for nic in interfaces or [None]:
                server = resources.enter_context(Server((str(ip), port), Handler, bind_and_activate=False))
                if nic:
                    server.socket.setsockopt(socket.SOL_SOCKET, socket.SO_BINDTODEVICE, os.fsencode(nic) + b"\0")
                server.server_bind()
                server.server_activate()
                port = server.server_port
                server.context = context
                server.bump = lambda key, nonce=None, delay=None, bound=nic: bump(key, bound, nonce, delay)
                listeners.append(server)
            fixture = Fixture(f"https://{ip}:{port}{PREFIX}root", (tmp / "ca.pem").read_text(),
                              hashlib.sha256(books[1]).hexdigest(), interfaces[0] if len(interfaces)==1 else None,
                              interfaces)
            for server in listeners:
                thread = threading.Thread(target=server.serve_forever, daemon=True)
                thread.start()
                resources.callback(thread.join)
                resources.callback(server.shutdown)
            yield fixture


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bind", required=True)
    parser.add_argument("--interface", action="append", help="bind a Linux LAN interface; repeat for two on one subnet")
    parser.add_argument("--state-dir", type=Path, required=True)
    args = parser.parse_args()
    os.umask(0o077)
    with serve(args.bind, args.state_dir, args.interface) as fixture:
        with (args.state_dir / "public.json").open("x") as config:
            json.dump(vars(fixture), config)
        try:
            threading.Event().wait()
        except KeyboardInterrupt:
            pass
