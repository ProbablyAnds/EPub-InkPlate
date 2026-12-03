#!/usr/bin/env python3
"""Exercise the edition journal and real renderer on a generated local EPUB and disposable card."""
from pathlib import Path
import argparse
import hashlib
import os
import shutil
import struct
import zlib
import subprocess
import tempfile
import time
import zipfile
from xml.sax.saxutils import escape

REPO = Path(__file__).resolve().parents[1]


def fixture(path):
    paragraphs = "".join(f"<p>Passage {n}. " + escape("This is ordinary offline reading text. " * 8) + "</p>"
                         for n in range(30))
    def chunk(kind, data):
        return struct.pack(">I",len(data)) + kind + data + struct.pack(">I",zlib.crc32(kind+data))
    grey = b"".join(b"\0" + bytes([16 if row%2 else 224])*32 for row in range(32))
    cover = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR",struct.pack(">IIBBBBB",32,32,8,0,0,0,0)) +
             chunk(b"IDAT",zlib.compress(grey)) + chunk(b"IEND",b""))
    body = ("<html xmlns='http://www.w3.org/1999/xhtml'><body><h1>Source passages</h1>"
            "<p>Opening text.</p><img src='absent.png' alt='Detailed alternate illustration'/>"
            + paragraphs + "<h2 id='target'>Recognisable target</h2>" + paragraphs + "</body></html>")
    with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_DEFLATED) as epub:
        epub.writestr("mimetype", "application/epub+zip", compress_type=zipfile.ZIP_STORED)
        epub.writestr("META-INF/container.xml", """<container xmlns="urn:oasis:names:tc:opendocument:xmlns:container" version="1.0"><rootfiles>
          <rootfile full-path="OPS/book.opf" media-type="application/oebps-package+xml"/></rootfiles></container>""")
        epub.writestr("OPS/art.png",cover)
        font = bytearray((REPO / "SDCard/fonts/CrimsonPro-Regular.otf").read_bytes())
        key = hashlib.sha1(b"reader-model-fixture").digest()
        for i in range(min(1040, len(font))):
            font[i] ^= key[i % len(key)]
        epub.writestr("OPS/type.otf", font)
        epub.writestr("META-INF/encryption.xml", """<encryption xmlns="urn:oasis:names:tc:opendocument:xmlns:container"
          xmlns:enc="http://www.w3.org/2001/04/xmlenc#"><enc:EncryptedData>
          <enc:EncryptionMethod Algorithm="http://www.idpf.org/2008/embedding"/>
          <enc:CipherData><enc:CipherReference URI="OPS/type.otf"/></enc:CipherData></enc:EncryptedData></encryption>""")
        # A valid, unreferenced artwork asset makes this sideload larger than either network intake limit.
        # Keep it stored so the test exercises file bytes on the card, including the end of the ZIP.
        with epub.open(zipfile.ZipInfo("OPS/plate.svg"), "w") as asset:
            asset.write(b'<svg xmlns="http://www.w3.org/2000/svg" width="1" height="1"><!--')
            block = b" " * (1024 * 1024)
            for _ in range(33):
                asset.write(block)
            asset.write(b'--><rect width="1" height="1"/></svg>')
        epub.writestr("OPS/book.opf", """<package xmlns="http://www.idpf.org/2007/opf" xmlns:dc="http://purl.org/dc/elements/1.1/" version="3.0" unique-identifier="id">
          <metadata><dc:identifier id="id">reader-model-fixture</dc:identifier><dc:title>Reader model</dc:title><dc:language>en</dc:language></metadata>
          <manifest><item id="real-artwork" href="art.png" properties="cover-image" media-type="image/png"/><item id="chap" href="text/chapter.xhtml" media-type="application/xhtml+xml"/>
          <item id="plate" href="plate.svg" media-type="image/svg+xml"/>
          <item id="font" href="type.otf" media-type="application/vnd.ms-opentype"/>
          <item id="navigation" href="nav/toc.xhtml" properties="nav" media-type="application/xhtml+xml"/></manifest>
          <spine><itemref idref="chap"/></spine></package>""")
        epub.writestr("OPS/text/chapter.xhtml", body)
        epub.writestr("OPS/nav/toc.xhtml", """<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops"><body>
          <nav epub:type="toc"><ol><li><a href="../text/chapter.xhtml">Opening</a><ol><li>
          <a href="../../OPS/text/chapter.xhtml#t%61rget">Recognisable target</a></li><li>
          <a href="../text/chapter.xhtml#target">Same target</a></li></ol></li></ol></nav></body></html>""")


def run(scratch):
    scratch.mkdir(parents=True, exist_ok=True)
    card = Path(tempfile.mkdtemp(dir=scratch, prefix="card-"))
    (card / "books").mkdir()
    (card / ".fixture-only").touch()
    for name in ("fonts_list.xml", "config.txt"):
        shutil.copyfile(REPO / "SDCard" / name, card / name)
    shutil.copytree(REPO / "SDCard/fonts", card / "fonts")
    fixture(card / "books/model.epub")
    journal = scratch / "journal-test"
    subprocess.run(["g++", "-std=c++23", "-Wall", "-Wextra", "-Werror", "-I", "src", "-DEPUB_LINUX_BUILD=1",
                    "src/models/edition_state.cpp", "src/models/edition_digest.cpp", "test/edition_state_host.cpp",
                    "-lcrypto", "-o", str(journal)], cwd=REPO, check=True)
    subprocess.run([journal, tempfile.mkdtemp(dir=scratch, prefix="journal-")], check=True)
    power=scratch / "battery-policy-test"
    subprocess.run(["g++","-std=c++23","-Wall","-Wextra","-Werror","-pthread","-I","src","src/models/edition_state.cpp",
                    "test/battery_policy_host.cpp","-o",str(power)],cwd=REPO,check=True)
    subprocess.run([power,tempfile.mkdtemp(dir=scratch,prefix="power-")],check=True)
    objects = scratch / "objects"
    # A fixed private symlink under scratch keeps object flags reusable for local reruns.
    cardlink = scratch / "active-card"
    if cardlink.is_symlink():
        cardlink.unlink()
    cardlink.symlink_to(card, target_is_directory=True)
    makefile = scratch / "reader.mk"
    makefile.write_text(r'''include Makefile
-include $(BUILD)/test/reader_model_host.d
override CXXFLAGS += -DRIBBIT_HOST_I6P=1 -DMAIN_FOLDER=\"$(CARD)\" -include cstdint -include unistd.h
reader-model: $(filter-out $(BUILD)/src/main.o $(BUILD)/src/controllers/catalog_controller.o,$(OBJS)) $(BUILD)/test/reader_model_host.o
	$(CXX) $^ $(LDFLAGS) -o $(BUILD)/reader-model
''')
    subprocess.run(["make", "-s", "-f", str(makefile), "-j3", "TOUCH_TRIAL=1", f"BUILD={objects}",
                    f"CARD={cardlink}", "reader-model"], cwd=REPO, check=True)
    runtime = Path(tempfile.mkdtemp(dir=scratch,prefix="display-"))
    env = {**os.environ, "GDK_BACKEND": "broadway", "BROADWAY_DISPLAY": ":13", "XDG_RUNTIME_DIR": str(runtime)}
    socket = runtime / "renderer.sock"
    with subprocess.Popen(["broadwayd", "--unixsocket", str(socket), ":13"], env=env) as display:
        try:
            for _ in range(100):
                if socket.exists():
                    break
                if display.poll() is not None:
                    raise RuntimeError("GTK display exited")
                time.sleep(0.05)
            for args in ([], ["legacy"], ["reopen"]):
                if args == ["reopen"]:
                    # A structurally plausible cache with a damaged offset must be regenerated.
                    cache = card / "books/model.locs"
                    raw = bytearray(cache.read_bytes())
                    raw[-6] ^= 0x10
                    cache.write_bytes(raw)
                subprocess.run([objects / "reader-model", *args], cwd=REPO, env=env, check=True, timeout=120)
            source = card / "books/model.epub"
            assert source.stat().st_size > 32 * 1024 * 1024
            with source.open("rb") as stream:
                digest = hashlib.file_digest(stream, "sha256").hexdigest()
            assert any((card / "reader_state" / f"{digest}.{bank}").is_file() for bank in ("a", "b"))
            print("PASS 33 MiB sideload renders and restores from the full-file SHA-256 journal")
        finally:
            display.terminate()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--scratch", type=Path, help="reuse a dedicated disposable host-test build directory")
    args = parser.parse_args()
    if args.scratch:
        run(args.scratch.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix="rr-reader-") as tmp:
            run(Path(tmp))
