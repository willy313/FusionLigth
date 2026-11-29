#!/usr/bin/env python3
"""Decode every <w>x<h>.png in a directory with the standard library and compare with <w>x<h>.alpha."""
import glob, os, struct, sys, zlib

def check(path):
    data = open(path, "rb").read()
    assert data[:8] == b"\x89PNG\r\n\x1a\n", "bad signature"
    pos, chunks, idat, ihdr = 8, [], b"", None
    while pos < len(data):
        n, = struct.unpack(">I", data[pos:pos + 4]); typ = data[pos + 4:pos + 8]; body = data[pos + 8:pos + 8 + n]
        crc, = struct.unpack(">I", data[pos + 8 + n:pos + 12 + n])
        assert crc == zlib.crc32(typ + body) & 0xFFFFFFFF, "bad CRC in %s" % typ
        chunks.append(typ)
        if typ == b"IHDR": ihdr = struct.unpack(">IIBBBBB", body)
        if typ == b"IDAT": idat += body
        pos += 12 + n
    assert chunks[0] == b"IHDR" and chunks[-1] == b"IEND" and b"IDAT" in chunks, chunks
    w, h, depth, ctype, comp, filt, inter = ihdr
    assert (depth, comp, filt, inter) == (8, 0, 0, 0) and ctype in (6, 4, 3), ihdr
    bpp = {6: 4, 4: 2, 3: 1}[ctype]
    raw = zlib.decompress(idat)                       # also checks the zlib header and the Adler-32
    assert len(raw) == h * (1 + bpp * w), "wrong decoded size"
    alpha = open(path[:-4] + ".alpha", "rb").read()
    rgba_path = path[:-4] + ".rgba"
    if os.path.exists(rgba_path):                     # a colour image: every byte must match
        want = open(rgba_path, "rb").read()
        got = b"".join(raw[y * (1 + 4 * w) + 1:(y + 1) * (1 + 4 * w)] for y in range(h))
        assert ctype == 6 and got == want, "colour pixels differ"
        return w, h
    if ctype == 3:
        assert chunks.index(b"PLTE") < chunks.index(b"tRNS") < chunks.index(b"IDAT"), chunks
    for y in range(h):
        row = raw[y * (1 + bpp * w):(y + 1) * (1 + bpp * w)]
        assert row[0] == 0, "filter byte"
        px = row[1:]
        for c in range(bpp - 1):
            assert px[c::bpp] == b"\x00" * w, "colour must be 0"
        assert px[bpp - 1::bpp] == alpha[y * w:(y + 1) * w], "alpha (or palette index) mismatch in row %d" % y
    try:                                              # optional second opinion from a real image library
        from PIL import Image
        im = Image.open(path).convert("RGBA")
        assert im.size == (w, h) and im.getchannel("A").tobytes() == alpha, "PIL disagrees"
    except ImportError:
        pass
    return w, h

d = sys.argv[1]
files = sorted(glob.glob(os.path.join(d, "*.png")))
assert files, "no PNG files"
for f in files:
    print("png ok", os.path.basename(f), "%dx%d" % check(f))
