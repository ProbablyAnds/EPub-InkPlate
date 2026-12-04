#!/usr/bin/env python3
"""Compile and test the catalog model and import transaction against temporary HTTPS."""
from pathlib import Path
import json
import shlex
import subprocess
import tempfile

import lan_catalog

ROOT = Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory() as tmp:
    out = Path(tmp)
    def run(*args):
        subprocess.run(args, cwd=ROOT, check=True)
    run("c++", "-O1", "-std=c++23", "-pthread", "-DRIBBIT_CATALOG_TEST", "-Isrc",
        "test/catalog_worker_host.cpp", "-o", out/"catalog_worker_test")
    run(out/"catalog_worker_test")
    freetype=shlex.split(subprocess.check_output(["pkg-config","--cflags","--libs","freetype2"], text=True))
    run("c++","-O1","-std=c++23","-Isrc","test/catalog_status_host.cpp",*freetype,"-o",out/"catalog_status_test")
    run(out/"catalog_status_test")
    run("cc", "-O1", "-c", "components/zip/src/miniz.c", "-o", out/"miniz.o")
    run("c++", "-O1", "-std=c++23", "-DRIBBIT_CATALOG_TEST", "-Isrc", "-Icomponents/zip/src",
        "-Icomponents/pugixml/src", "test/catalog_host.cpp", "src/models/opds.cpp",
        "src/models/opds_import.cpp", "src/models/catalog_queue.cpp", "src/models/edition_digest.cpp", "src/models/opds_book.cpp", "components/pugixml/src/pugixml.cpp",
        out/"miniz.o", "-lcrypto", "-lcurl", "-o", out/"catalog_test")
    run("c++", "-O1", "-std=c++23", "-pthread", "-DRIBBIT_CATALOG_TEST", "-Isrc", "-Icomponents/zip/src",
        "-Icomponents/pugixml/src", "test/paired_upload_host.cpp", "src/models/opds_import.cpp",
        "src/models/opds.cpp", "src/models/edition_digest.cpp", "src/models/opds_book.cpp",
        "components/pugixml/src/pugixml.cpp", out/"miniz.o", "-lcrypto", "-o", out/"paired_test")
    run(out/"paired_test",out)
    with lan_catalog.serve("127.0.0.1", out) as fixture:
        pem = out/"trust.pem"
        pem.write_text(fixture.ca_pem)
        run(out/"catalog_test", fixture.url, pem, fixture.sha256, out)
        counts = json.loads((out/"stats.json").read_text())
        assert counts["tcp"] >= counts["tls"] >= counts["get"] > 0
        print("PASS temporary HTTPS fixture socket counters")
