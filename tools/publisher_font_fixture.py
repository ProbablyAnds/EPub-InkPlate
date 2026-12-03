"""Generate a compact deterministic EPUB with an IDPF-obfuscated bundled font."""
import hashlib
import io
from pathlib import Path
import zipfile


FONT = Path(__file__).resolve().parents[1] / "SDCard/fonts/CrimsonPro-Regular.otf"
IDENTIFIER = "urn:ribbit:publisher-typeproof"


def build():
    original = FONT.read_bytes()
    encoded = bytearray(original)
    key = hashlib.sha1(IDENTIFIER.encode("ascii")).digest()
    for index in range(min(1040, len(encoded))):
        encoded[index] ^= key[index % len(key)]
    target = io.BytesIO()
    with zipfile.ZipFile(target, "w") as epub:
        def add(name, content, stored=False):
            info = zipfile.ZipInfo(name, (2000, 1, 1, 0, 0, 0))
            info.compress_type = zipfile.ZIP_STORED if stored else zipfile.ZIP_DEFLATED
            epub.writestr(info, content)
        add("mimetype", "application/epub+zip", stored=True)
        add("META-INF/container.xml", """<container xmlns="urn:oasis:names:tc:opendocument:xmlns:container" version="1.0"><rootfiles>
            <rootfile full-path="OPS/book.opf" media-type="application/oebps-package+xml"/></rootfiles></container>""")
        add("META-INF/encryption.xml", """<encryption xmlns="urn:oasis:names:tc:opendocument:xmlns:container" xmlns:enc="http://www.w3.org/2001/04/xmlenc#">
            <enc:EncryptedData><enc:EncryptionMethod Algorithm="http://www.idpf.org/2008/embedding"/>
            <enc:CipherData><enc:CipherReference URI="OPS/type.otf"/></enc:CipherData></enc:EncryptedData></encryption>""")
        add("OPS/book.opf", f"""<package xmlns="http://www.idpf.org/2007/opf" xmlns:dc="http://purl.org/dc/elements/1.1/" unique-identifier="edition" version="3.0">
            <metadata><dc:identifier id="secondary">other-reference</dc:identifier><dc:title>Typeproof</dc:title>
            <dc:creator>RibbitReader Fixture</dc:creator><dc:identifier id="edition">{IDENTIFIER}</dc:identifier>
            <dc:language>en</dc:language><meta property="dcterms:modified">2000-01-01T00:00:00Z</meta></metadata>
            <manifest><item id="one" href="one.xhtml" media-type="application/xhtml+xml"/><item id="two" href="two.xhtml" media-type="application/xhtml+xml"/>
            <item id="style" href="style.css" media-type="text/css"/><item id="font" href="type.otf" media-type="application/vnd.ms-opentype"/>
            <item id="nav" href="nav.xhtml" properties="nav" media-type="application/xhtml+xml"/></manifest>
            <spine><itemref idref="one"/><itemref idref="two"/></spine></package>""")
        add("OPS/style.css", """@font-face {font-family: "RRPublisher"; font-style: normal; font-weight: normal; src: url("type.otf");}
            p {font-family: "RRPublisher";}""")
        add("OPS/type.otf", encoded)
        for name, sentence in (("one", "Opening the printed specimen."), ("two", "Returning to the saved specimen.")):
            add(f"OPS/{name}.xhtml", f"""<html xmlns="http://www.w3.org/1999/xhtml"><head><title>Typeproof</title>
                <link rel="stylesheet" type="text/css" href="style.css"/></head><body><p>{sentence}</p></body></html>""")
        add("OPS/nav.xhtml", """<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops">
            <head><title>Contents</title></head><body><nav epub:type="toc"><ol><li><a href="one.xhtml">Opening</a></li>
            <li><a href="two.xhtml">Return</a></li></ol></nav></body></html>""")
    return target.getvalue(), hashlib.sha256(original).hexdigest()
