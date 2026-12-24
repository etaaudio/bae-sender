"""Make root:wheel the owner in an unsigned .pkg's (xar) table of contents, in place: pkg-owner.py <pkg>
productbuild puts the building user's name there. SPDX-License-Identifier: MIT"""
import hashlib
import re
import struct
import sys
import zlib

p = sys.argv[1]
d = open(p, "rb").read()
magic, hs, _, cl, ul, alg = struct.unpack(">4sHHQQI", d[:28])
toc = zlib.decompress(d[hs:hs + cl])
if magic != b"xar!" or len(toc) != ul or b"<signature" in toc or b"<x-signature" in toc:
    sys.exit(f"{p}: not an unsigned package")
style = re.search(rb'<checksum style="([^"]*)">', toc)[1].decode().replace("-", "")
head = re.search(rb"<checksum style=.*?</checksum>", toc, re.S)[0]
at, size = (int(re.search(rb"<%s>(\d+)<" % k, head)[1]) for k in (b"offset", b"size"))
heap = d[hs + cl:]
if heap[at:at + size] != hashlib.new(style, d[hs:hs + cl]).digest():
    sys.exit(f"{p}: its checksum isn't where expected")
for tag, v in ((b"user", b"root"), (b"group", b"wheel"), (b"uid", b"0"), (b"gid", b"0")):
    toc = re.sub(b"<%s>[^<]*</%s>" % (tag, tag), b"<%s>%s</%s>" % (tag, v, tag), toc)
z = zlib.compress(toc, 9)
with open(p, "wb") as f:
    f.write(d[:8] + struct.pack(">QQ", len(z), len(toc)) + d[24:hs] + z + heap[:at] + hashlib.new(style, z).digest() + heap[at + size:])
