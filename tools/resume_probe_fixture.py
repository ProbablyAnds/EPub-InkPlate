"""Build the multi-chapter EPUB used to exercise the Library Resume button."""
import argparse
import hashlib
import io
from pathlib import Path
import struct
import zipfile
import zlib


def build():
    def png_chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    cover = (b"\x89PNG\r\n\x1a\n" + png_chunk(b"IHDR", struct.pack(">IIBBBBB",32,32,8,0,0,0,0)) +
             png_chunk(b"IDAT",zlib.compress(b"".join(b"\0"+bytes([24 if y%3 else 224])*32 for y in range(32)))) +
             png_chunk(b"IEND",b""))
    target=io.BytesIO()
    with zipfile.ZipFile(target,"w") as book:
        def add(name, data):
            book.writestr(zipfile.ZipInfo(name,(2000,1,1,0,0,0)),data)
        add("mimetype","application/epub+zip")
        add("META-INF/container.xml",'<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container"><rootfiles><rootfile full-path="OPS/book.opf" media-type="application/oebps-package+xml"/></rootfiles></container>')
        manifest=[]; spine=[]; navigation=[]
        for n in range(67):
            name=f"c{n:02d}"
            manifest.append(f'<item id="{name}" href="{name}.xhtml" media-type="application/xhtml+xml"/>')
            spine.append(f'<itemref idref="{name}"/>')
            navigation.append(f'<navPoint id="{name}" playOrder="{n+1}"><navLabel><text>Part {n+1}</text></navLabel><content src="{name}.xhtml"/></navPoint>')
            if n:
                paragraph="Frogs shelter in the reeds beside the pond. A stone marks the path home. "
                body=f"<h1>Part {n+1}</h1>" + "".join(f"<p>Passage {i}. {paragraph*3}</p>" for i in range(43))
            else:
                body='<div><img src="cover.png" alt="A striped field guide cover"/></div>'
            add(f"OPS/{name}.xhtml",f'<html xmlns="http://www.w3.org/1999/xhtml"><head><title>Field guide</title></head><body>{body}</body></html>')
        add("OPS/cover.png",cover)
        add("OPS/book.opf",'<package xmlns="http://www.idpf.org/2007/opf" xmlns:dc="http://purl.org/dc/elements/1.1/" version="2.0" unique-identifier="uid">'
            '<metadata><dc:identifier id="uid">urn:rr:resume-fixture</dc:identifier><dc:title>Pond field guide</dc:title>'
            '<dc:creator>Fixture author</dc:creator><dc:language>en</dc:language><meta name="cover" content="cover"/></metadata>'
            '<manifest><item id="cover" href="cover.png" media-type="image/png"/><item id="toc" href="toc.ncx" media-type="application/x-dtbncx+xml"/>' +
            "".join(manifest)+'</manifest><spine toc="toc">'+''.join(spine)+'</spine></package>')
        add("OPS/toc.ncx",'<ncx xmlns="http://www.daisy.org/z3986/2005/ncx/" version="2005-1"><head><meta name="dtb:uid" content="urn:rr:resume-fixture"/></head>'
            '<docTitle><text>Pond field guide</text></docTitle><navMap>'+''.join(navigation)+'</navMap></ncx>')
    return target.getvalue()


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output",type=Path)
    args=parser.parse_args()
    epub=build()
    args.output.write_bytes(struct.pack("<I",len(epub))+hashlib.sha256(epub).digest()+zlib.compress(epub,9))
