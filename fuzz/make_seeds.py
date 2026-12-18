# SPDX-License-Identifier: MIT
"""Writes the seed corpora in fuzz/corpus (small, deterministic, our own data).

The seeds cover every PNG colour type and bit depth, interlacing, palette and
colour-key transparency, ancillary chunks, split image data, and ZIP archives
with stored, deflated, empty, Zip64, commented, prefixed and data-descriptor
members. Run it again after changing it; the files are committed.
"""
import io
import random
import struct
import zipfile
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent / "corpus"


def chunk(kind, data):
    return (struct.pack(">I", len(data)) + kind + data
            + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF))


def pack_row(samples, depth):
    if depth == 8:
        return bytes(samples)
    if depth == 16:
        return b"".join(struct.pack(">H", s) for s in samples)
    out, acc, bits = bytearray(), 0, 0
    for s in samples:
        acc = (acc << depth) | s
        bits += depth
        if bits == 8:
            out.append(acc)
            acc, bits = 0, 0
    if bits:
        out.append(acc << (8 - bits))
    return bytes(out)


CHANNELS = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}
ADAM7 = [(0, 0, 8, 8), (4, 0, 8, 8), (0, 4, 4, 8), (2, 0, 4, 4), (0, 2, 2, 4), (1, 0, 2, 2), (0, 1, 1, 2)]


def png(width, height, color, depth, rng, interlace=0, extra_before=(), extra_after=(),
        palette_size=None, idat_parts=1, filters=(0, 1, 2, 3, 4)):
    ch = CHANNELS[color]
    maxv = (1 << depth) - 1
    if color == 3:
        palette_size = palette_size or min(1 << depth, 7)
        maxv = palette_size - 1
        filters = (0,)  # other filters would turn the bytes into out-of-range indices
    pixels = [[[rng.randint(0, maxv) for _ in range(ch)] for _ in range(width)] for _ in range(height)]

    def rows_of(xs, ys):
        raw = bytearray()
        for n, y in enumerate(ys):
            raw.append(filters[n % len(filters)])  # filter type only; data is unfiltered bytes
            raw += pack_row([s for x in xs for s in pixels[y][x]], depth)
        return raw

    if interlace:
        raw = bytearray()
        for x0, y0, dx, dy in ADAM7:
            xs, ys = range(x0, width, dx), range(y0, height, dy)
            if len(xs) and len(ys):
                raw += rows_of(xs, ys)
    else:
        raw = rows_of(range(width), range(height))
    z = zlib.compress(bytes(raw), 9)

    out = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, depth, color, 0, 0, interlace))
    for kind, data in extra_before:
        out += chunk(kind, data)
    if color == 3:
        out += chunk(b"PLTE", bytes(rng.randrange(256) for _ in range(3 * palette_size)))
    step = max(1, -(-len(z) // idat_parts))
    for i in range(0, len(z), step):
        out += chunk(b"IDAT", z[i:i + step])
    for kind, data in extra_after:
        out += chunk(kind, data)
    return out + chunk(b"IEND", b"")


def png_seeds():
    rng = random.Random(1)
    seeds = {}
    formats = [(0, d) for d in (1, 2, 4, 8, 16)] + [(3, d) for d in (1, 2, 4, 8)] + \
              [(c, d) for c in (2, 4, 6) for d in (8, 16)]
    for color, depth in formats:
        seeds[f"c{color}_d{depth}.png"] = png(5, 3, color, depth, rng)
        seeds[f"c{color}_d{depth}_interlaced.png"] = png(9, 9, color, depth, rng, interlace=1)
    # tRNS must follow PLTE, so it is inserted after the generated palette.
    seeds["palette_trns.png"] = _insert_after(png(6, 4, 3, 4, rng, palette_size=5), b"PLTE",
                                              chunk(b"tRNS", bytes([0, 128, 255])))
    seeds["gray_key.png"] = png(4, 4, 0, 8, rng, extra_before=[(b"tRNS", struct.pack(">H", 7))])
    seeds["rgb_key.png"] = png(4, 4, 2, 16, rng, extra_before=[(b"tRNS", struct.pack(">HHH", 1, 2, 3))])
    seeds["rgb_bkgd_text.png"] = png(4, 3, 2, 8, rng, extra_before=[
        (b"gAMA", struct.pack(">I", 45455)), (b"bKGD", struct.pack(">HHH", 10, 20, 30)),
        (b"pHYs", struct.pack(">IIB", 2835, 2835, 1))],
        extra_after=[(b"tEXt", b"Comment\x00seed"), (b"zTXt", b"Title\x00\x00" + zlib.compress(b"zr seed")),
                     (b"tIME", struct.pack(">HBBBBB", 2026, 12, 18, 12, 0, 0))])
    seeds["palette_hist_sbit.png"] = _insert_after(
        png(4, 4, 3, 2, rng, palette_size=3, extra_before=[(b"sBIT", bytes([5, 6, 5]))]),
        b"PLTE", chunk(b"hIST", struct.pack(">HHH", 5, 6, 5)))
    seeds["rgb_suggested_palette.png"] = _insert_after(png(3, 3, 2, 8, rng), b"IHDR",
                                                       chunk(b"PLTE", bytes(range(9))))
    seeds["icc_unknown_safe.png"] = png(4, 4, 6, 8, rng, extra_before=[
        (b"iCCP", b"icc\x00\x00" + zlib.compress(bytes(64))), (b"zrSd", b"safe to copy")])
    seeds["split_idat.png"] = png(16, 16, 2, 8, rng, idat_parts=5)
    seeds["wide_row.png"] = png(300, 1, 0, 1, rng)
    seeds["tall_column.png"] = png(1, 300, 4, 8, rng)
    return seeds


def _insert_after(data, kind, new_chunk):
    pos = 8
    while pos < len(data):
        length = struct.unpack(">I", data[pos:pos + 4])[0]
        end = pos + 12 + length
        if data[pos + 4:pos + 8] == kind:
            return data[:end] + new_chunk + data[end:]
        pos = end
    raise ValueError(kind)


def zip_bytes(members, comment=b"", force_zip64=False, prefix=b""):
    buf = io.BytesIO()
    buf.write(prefix)
    with zipfile.ZipFile(buf, "a" if prefix else "w") as z:
        z.comment = comment
        for name, data, method in members:
            info = zipfile.ZipInfo(name, date_time=(2026, 12, 18, 12, 0, 0))
            info.compress_type = method
            with z.open(info, "w", force_zip64=force_zip64) as f:
                f.write(data)
    return buf.getvalue()


class Unseekable(io.RawIOBase):
    """Makes zipfile write data descriptors (it cannot seek back)."""

    def __init__(self):
        self.buf = bytearray()

    def writable(self):
        return True

    def write(self, b):
        self.buf += b
        return len(b)


def zip_seeds():
    rng = random.Random(2)
    text = b" ".join(rng.choice([b"zopfli", b"repack", b"deflate", b"png", b"zip", b"block"])
                     for _ in range(300))
    noise = bytes(rng.randrange(256) for _ in range(500))
    S, D = zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED
    seeds = {
        "stored.zip": zip_bytes([("a.txt", text, S)]),
        "deflated.zip": zip_bytes([("a.txt", text, D), ("b.bin", noise, D)]),
        "empty_and_dir.zip": zip_bytes([("dir/", b"", S), ("empty.txt", b"", D), ("x", b"x", D)]),
        "comment.zip": zip_bytes([("c.txt", text[:200], D)], comment=b"archive comment"),
        "zip64.zip": zip_bytes([("big.txt", text, D)], force_zip64=True),
        "prefixed.zip": zip_bytes([("p.txt", text[:300], D)], prefix=b"#!/bin/sh\nexit 0\n"),
        "mimetype.zip": zip_bytes([("mimetype", b"application/epub+zip", S), ("c.xhtml", text, D)]),
    }
    raw = Unseekable()
    with zipfile.ZipFile(raw, "w") as z:
        info = zipfile.ZipInfo("stream.txt", date_time=(2026, 12, 18, 12, 0, 0))
        info.compress_type = D
        z.writestr(info, text)
    seeds["data_descriptor.zip"] = bytes(raw.buf)
    return seeds


def deflate_seeds():
    rng = random.Random(3)
    words = [b"the ", b"quick ", b"brown ", b"fox ", b"jumps ", b"over ", b"lazy ", b"dog "]
    text = b"".join(rng.choice(words) for _ in range(800))
    seeds = {}
    for sel in (0x00, 0x23, 0x0E, 0x3F):  # option byte, see fuzz_deflate.cpp
        seeds[f"text_{sel:02x}.bin"] = bytes([sel]) + text
    seeds["zeros.bin"] = bytes([0x21]) + bytes(5000)
    seeds["random.bin"] = bytes([0x05]) + bytes(rng.randrange(256) for _ in range(3000))
    block = bytes(rng.randrange(256) for _ in range(700))
    seeds["repeats.bin"] = bytes([0x2A]) + block * 6
    seeds["short.bin"] = bytes([0x20, 0x41])
    return seeds


def main():
    for name, seeds in (("png", png_seeds()), ("zip", zip_seeds()), ("deflate", deflate_seeds())):
        d = ROOT / name
        d.mkdir(parents=True, exist_ok=True)
        for old in d.iterdir():
            old.unlink()
        for fname, data in sorted(seeds.items()):
            (d / fname).write_bytes(data)
        print(f"{name}: {len(seeds)} files, {sum(map(len, seeds.values()))} bytes")


if __name__ == "__main__":
    main()
