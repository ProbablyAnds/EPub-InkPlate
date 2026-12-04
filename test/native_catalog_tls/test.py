#!/usr/bin/env python3
"""Run the production TLS adapter against a local TLS server using the pinned IDF mbedTLS source."""
import argparse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import os
from pathlib import Path
import ssl
import subprocess
from tempfile import TemporaryDirectory
from threading import Thread


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sdk = os.getenv("IDF_PATH")
    parser.add_argument("--mbedtls-source", type=Path, required=not sdk,
                        default=Path(sdk) / "components/mbedtls/mbedtls" if sdk else None)
    parser.add_argument("--mbedtls-build", type=Path,
                        help="reuse an existing native host build of the same mbedTLS source")
    args = parser.parse_args()
    src = args.mbedtls_source.resolve()
    here = Path(__file__).resolve().parent
    firmware = here.parents[1]
    with TemporaryDirectory(prefix="rr-native-https-") as temp:
        work = Path(temp)
        def run(*cmd):
            subprocess.run(cmd, cwd=work, stdin=subprocess.DEVNULL, check=True)

        build = args.mbedtls_build or (work / "build")
        if not args.mbedtls_build:
            run("cmake", "-S", src, "-B", build, "-DENABLE_TESTING=OFF", "-DENABLE_PROGRAMS=OFF")
            run("cmake", "--build", build, "--parallel", "4")
        for header in ["esp_transport.h", "esp_crt_bundle.h", "esp_random.h", "esp_timer.h"]:
            (work / header).write_text('#include "platform.hpp"\n')
        run("c++", "-std=c++23", "-O1", "-g", "-DINKPLATE_6PLUS=1", "-DEPUB_INKPLATE_BUILD=1",
            "-DRR_HAS_MICROLINK=1", "-DCONFIG_MBEDTLS_HAVE_TIME_DATE=1",
            "-DCONFIG_ESP_HTTP_CLIENT_ENABLE_CUSTOM_TRANSPORT=1", "-DCONFIG_MBEDTLS_SSL_PROTO_TLS1_3=1",
            "-I", work, "-I", here, "-I", firmware / "src", "-I", src / "include",
            here / "host.cpp", firmware / "src/controllers/native_catalog_tls.cpp",
            "-L", build / "library", "-lmbedtls", "-lmbedx509", "-lmbedcrypto",
            "-o", work / "test-native-https")
        for label in ["trusted", "unrelated"]:
            run("openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256",
                "-nodes", "-days", "2", "-subj", f"/CN=fixture-{label}", "-keyout", label + ".key",
                "-out", label + ".pem", "-addext", "basicConstraints=critical,CA:TRUE",
                "-addext", "keyUsage=critical,keyCertSign")
        run("openssl", "req", "-new", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256", "-nodes",
            "-subj", "/CN=catalog.fixture.test", "-keyout", "leaf.key", "-out", "leaf.csr")
        (work / "extensions").write_text("subjectAltName=DNS:catalog.fixture.test\n"
                                        "basicConstraints=CA:FALSE\nkeyUsage=digitalSignature\n"
                                        "extendedKeyUsage=serverAuth\n")
        run("openssl", "x509", "-req", "-days", "2", "-in", "leaf.csr", "-CA", "trusted.pem",
            "-CAkey", "trusted.key", "-CAcreateserial", "-extfile", "extensions", "-out", "leaf.pem")
        hosts, sni = [], []
        class Handler(BaseHTTPRequestHandler):
            def do_GET(self):
                hosts.append(self.headers["Host"])
                body = b"protected fixture"
                self.send_response(200)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def finish(self):
                super().finish()
                if getattr(self, "path", None) == "/fixture":
                    self.request.settimeout(0.5)
                    try:
                        self.request.unwrap().close()
                    except OSError:
                        pass

            def log_message(self, *_args):
                pass

        with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
            context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            context.load_cert_chain(work / "leaf.pem", work / "leaf.key")
            context.set_servername_callback(lambda _ssl, name, _ctx: sni.append(name))
            server.socket = context.wrap_socket(server.socket, server_side=True)
            thread = Thread(target=server.serve_forever, daemon=True)
            thread.start()
            try:
                run(work / "test-native-https", str(server.server_port), work / "trusted.pem", work / "unrelated.pem")
            finally:
                server.shutdown()
                thread.join()
            if (hosts != ["catalog.fixture.test", "catalog.fixture.test"] or
                    sni[:4] != ["catalog.fixture.test", "catalog.fixture.test", "different.fixture.test", "catalog.fixture.test"]):
                raise AssertionError("SNI/Host mismatch or a rejected client sent application data")
            print("PASS observed full hostname in SNI and Host, zero HTTP requests on rejected handshakes")


if __name__ == "__main__":
    main()
