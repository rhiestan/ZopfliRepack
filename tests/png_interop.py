# SPDX-License-Identifier: MIT
"""Interoperability tests for zrpng.

Generates PNG files with a small pure-Python encoder (all colour types and bit
depths, optional Adam7 interlacing, arbitrary extra chunks), recompresses them
with zrpng and checks the results with a pure-Python decoder: identical pixels
(canonical RGBA16), ancillary chunks preserved, output not interlaced and not
larger. Also covers dry runs, --output, --keep-time, refused inputs and
idempotence. Standard library only.

Usage: png_interop.py --zrpng PATH --workdir DIR
"""

import argparse
import os
import random
import shutil
import struct
import subprocess
import sys
import time
import traceback
import zlib

ZRPNG = ""
WORKDIR = ""

SIGNATURE = b"\x89PNG\r\n\x1a\n"
CHANNELS = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}
ADAM7 = [(0, 0, 8, 8), (4, 0, 8, 8), (0, 4, 4, 8), (2, 0, 4, 4),
         (0, 2, 2, 4), (1, 0, 2, 2), (0, 1, 1, 2)]


class Fail(Exception):
    pass


def check(cond, message):
    if not cond:
        raise Fail(message)


# ---------------------------------------------------------------------------
# PNG encoder


def chunk(ctype, data=b""):
    body = ctype + data
    return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body))


def pack_row(samples, depth):
    """Packs a list of samples of `depth` bits into bytes (big-endian)."""
    if depth == 8:
        return bytes(samples)
    if depth == 16:
        return b"".join(struct.pack(">H", s) for s in samples)
    out = bytearray((len(samples) * depth + 7) // 8)
    for i, s in enumerate(samples):
        bit = i * depth
        out[bit >> 3] |= s << (8 - depth - (bit & 7))
    return bytes(out)


def unpack_row(data, count, depth):
    if depth == 8:
        return list(data[:count])
    if depth == 16:
        return list(struct.unpack(">%dH" % count, data[:2 * count]))
    mask = (1 << depth) - 1
    return [(data[(i * depth) >> 3] >> (8 - depth - ((i * depth) & 7))) & mask
            for i in range(count)]


def paeth(a, b, c):
    p = a + b - c
    pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    return b if pb <= pc else c


def filter_rows(rows, bpp, filters):
    """rows: list of bytes. filters: list of filter type per row."""
    out = bytearray()
    prev = bytes(len(rows[0])) if rows else b""
    for row, ft in zip(rows, filters):
        out.append(ft)
        for i, x in enumerate(row):
            a = row[i - bpp] if i >= bpp else 0
            b = prev[i]
            c = prev[i - bpp] if i >= bpp else 0
            if ft == 0:
                p = 0
            elif ft == 1:
                p = a
            elif ft == 2:
                p = b
            elif ft == 3:
                p = (a + b) >> 1
            else:
                p = paeth(a, b, c)
            out.append((x - p) & 255)
        prev = row
    return bytes(out)


def unfilter_rows(data, rowlen, nrows, bpp):
    rows = []
    prev = bytes(rowlen)
    pos = 0
    for _ in range(nrows):
        ft = data[pos]
        raw = bytearray(data[pos + 1:pos + 1 + rowlen])
        pos += 1 + rowlen
        for i in range(rowlen):
            a = raw[i - bpp] if i >= bpp else 0
            b = prev[i]
            c = prev[i - bpp] if i >= bpp else 0
            if ft == 0:
                p = 0
            elif ft == 1:
                p = a
            elif ft == 2:
                p = b
            elif ft == 3:
                p = (a + b) >> 1
            elif ft == 4:
                p = paeth(a, b, c)
            else:
                raise Fail("bad filter type %d" % ft)
            raw[i] = (raw[i] + p) & 255
        rows.append(bytes(raw))
        prev = bytes(raw)
    return rows, pos


class Img:
    """samples[y][x*channels + c]; palette as list of (r,g,b); trns bytes."""

    def __init__(self, w, h, ctype, depth, samples, palette=None, trns=None):
        self.w, self.h, self.ctype, self.depth = w, h, ctype, depth
        self.samples = samples
        self.palette = palette
        self.trns = trns


def pass_geometry(w, h, interlace):
    if not interlace:
        return [(0, 0, 1, 1)]
    return ADAM7


def encode_png(img, interlace=False, extra_before=(), extra_after=(), rng=None,
               trns_placement=True):
    """extra_before: chunks (type, data) placed after PLTE/tRNS, before IDAT
    unless the type is listed in EARLY (gAMA etc. go right after IHDR)."""
    rng = rng or random.Random(1)
    ch = CHANNELS[img.ctype]
    bpp = max(1, ch * img.depth // 8)
    raw = bytearray()
    for x0, y0, dx, dy in pass_geometry(img.w, img.h, interlace):
        pw = (img.w - x0 + dx - 1) // dx if img.w > x0 else 0
        ph = (img.h - y0 + dy - 1) // dy if img.h > y0 else 0
        if not pw or not ph:
            continue
        rows = []
        for y in range(ph):
            src = img.samples[y0 + y * dy]
            sel = []
            for x in range(pw):
                sel.extend(src[(x0 + x * dx) * ch:(x0 + x * dx) * ch + ch])
            rows.append(pack_row(sel, img.depth))
        raw += filter_rows(rows, bpp, [rng.randrange(5) for _ in rows])
    out = SIGNATURE
    out += chunk(b"IHDR", struct.pack(">IIBBBBB", img.w, img.h, img.depth, img.ctype, 0, 0,
                                       1 if interlace else 0))
    for t, d in extra_before:
        out += chunk(t, d)
    if img.palette is not None:
        out += chunk(b"PLTE", b"".join(bytes(c) for c in img.palette))
    if img.trns is not None:
        out += chunk(b"tRNS", img.trns)
    out += chunk(b"IDAT", zlib.compress(bytes(raw), 1))
    for t, d in extra_after:
        out += chunk(t, d)
    out += chunk(b"IEND")
    return out


# ---------------------------------------------------------------------------
# PNG decoder to canonical RGBA16


def parse_chunks(data):
    check(data[:8] == SIGNATURE, "bad signature")
    pos = 8
    chunks = []
    while pos < len(data):
        n = struct.unpack_from(">I", data, pos)[0]
        t = data[pos + 4:pos + 8]
        d = data[pos + 8:pos + 8 + n]
        crc = struct.unpack_from(">I", data, pos + 8 + n)[0]
        check(zlib.crc32(t + d) == crc, "CRC error in %r" % t)
        chunks.append((t, d))
        pos += 12 + n
    check(chunks and chunks[-1][0] == b"IEND", "no IEND")
    return chunks


def decode_png(data):
    """Returns (width, height, pixels, info); pixels is a list of rows of
    (r, g, b, a) 16-bit tuples. info has ctype, depth, interlace, chunks."""
    chunks = parse_chunks(data)
    w, h, depth, ctype, _, _, interlace = struct.unpack(">IIBBBBB", chunks[0][1])
    plte = trns = None
    idat = b""
    for t, d in chunks:
        if t == b"PLTE":
            plte = [tuple(d[i:i + 3]) for i in range(0, len(d), 3)]
        elif t == b"tRNS":
            trns = d
        elif t == b"IDAT":
            idat += d
    raw = zlib.decompress(idat)
    ch = CHANNELS[ctype]
    bpp = max(1, ch * depth // 8)
    samples = [[0] * (w * ch) for _ in range(h)]
    pos = 0
    for x0, y0, dx, dy in pass_geometry(w, h, interlace):
        pw = (w - x0 + dx - 1) // dx if w > x0 else 0
        ph = (h - y0 + dy - 1) // dy if h > y0 else 0
        if not pw or not ph:
            continue
        rowlen = (pw * ch * depth + 7) // 8
        rows, used = unfilter_rows(raw[pos:], rowlen, ph, bpp)
        pos += used
        for y, row in enumerate(rows):
            vals = unpack_row(row, pw * ch, depth)
            for x in range(pw):
                for c in range(ch):
                    samples[y0 + y * dy][(x0 + x * dx) * ch + c] = vals[x * ch + c]
    check(pos == len(raw), "trailing image data")

    def scale(v):
        return v * 65535 // ((1 << depth) - 1)

    key = None
    if trns is not None and ctype == 0:
        key = (struct.unpack(">H", trns[:2])[0],)
    elif trns is not None and ctype == 2:
        key = struct.unpack(">HHH", trns[:6])
    pixels = []
    for y in range(h):
        s = samples[y]
        row = []
        for x in range(w):
            if ctype == 0:
                g = scale(s[x])
                a = 0 if key and s[x] == key[0] else 65535
                row.append((g, g, g, a))
            elif ctype == 2:
                v = tuple(s[3 * x:3 * x + 3])
                a = 0 if key and v == key else 65535
                row.append((scale(v[0]), scale(v[1]), scale(v[2]), a))
            elif ctype == 3:
                r, g, b = plte[s[x]]
                a = trns[s[x]] if trns is not None and s[x] < len(trns) else 255
                row.append((r * 257, g * 257, b * 257, a * 257))
            elif ctype == 4:
                g = scale(s[2 * x])
                row.append((g, g, g, scale(s[2 * x + 1])))
            else:
                row.append(tuple(scale(v) for v in s[4 * x:4 * x + 4]))
        pixels.append(row)
    info = {"ctype": ctype, "depth": depth, "interlace": interlace, "chunks": chunks,
            "plte": plte, "trns": trns}
    return w, h, pixels, info


# ---------------------------------------------------------------------------
# test image generators


def gradient_img(w, h, ctype, depth, rng, noise=2, levels=None, palette=None, trns=None):
    ch = CHANNELS[ctype]
    top = (1 << depth) - 1 if ctype != 3 else len(palette) - 1
    samples = []
    for y in range(h):
        row = []
        for x in range(w):
            for c in range(ch):
                if ctype == 3:
                    v = ((x // 3 + y // 3) * (c + 1)) % (top + 1)
                else:
                    v = ((x * (c + 2) + y * (3 - c)) * (top + 1) // max(w + h, 1)
                         + rng.randrange(noise + 1)) % (top + 1)
                if levels is not None:
                    v = levels[v % len(levels)]
                row.append(v)
        samples.append(row)
    return Img(w, h, ctype, depth, samples, palette, trns)


def make_cases():
    rng = random.Random(1234)
    cases = []

    def add(name, img, **kw):
        cases.append((name, encode_png(img, rng=random.Random(len(cases)), **kw)))

    pal4 = [(255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 255, 0)]
    add("rgb8 gradient", gradient_img(60, 40, 2, 8, rng))
    add("rgb8 interlaced", gradient_img(37, 29, 2, 8, rng), interlace=True)
    add("rgba8 few colours binary alpha",
        gradient_img(50, 30, 6, 8, rng, noise=0, levels=[0, 255]))
    add("rgba16 interlaced", gradient_img(21, 17, 6, 16, rng), interlace=True)
    add("gray16 multiples of 257",
        gradient_img(40, 30, 0, 16, rng, noise=1, levels=[i * 257 for i in range(0, 256, 3)]))
    add("gray8 only 0/255", gradient_img(48, 32, 0, 8, rng, noise=0, levels=[0, 255]))
    add("gray2", gradient_img(33, 20, 0, 2, rng))
    add("gray alpha 8", gradient_img(30, 30, 4, 8, rng))
    add("palette 4-bit with tRNS",
        gradient_img(40, 40, 3, 4, rng, palette=pal4 + [(9, 9, 9)] * 12,
                     trns=bytes([0, 128, 255])))
    add("palette 8-bit unused entries, interlaced",
        gradient_img(31, 23, 3, 8, rng,
                     palette=[(i, 255 - i, i * 3 % 256) for i in range(256)]), interlace=True)
    add("gray key tRNS", gradient_img(30, 30, 0, 8, rng, trns=struct.pack(">H", 100)))
    add("rgb key tRNS", gradient_img(30, 30, 2, 8, rng, noise=0, levels=[0, 10, 20, 255],
                                     trns=struct.pack(">HHH", 10, 10, 10)))
    add("text, time, gAMA, pHYs",
        gradient_img(40, 40, 2, 8, rng),
        extra_before=[(b"gAMA", struct.pack(">I", 45455)),
                      (b"pHYs", struct.pack(">IIB", 2835, 2835, 1)),
                      (b"tEXt", b"Title\0A test image"),
                      (b"iTXt", b"Comment\0\0\0en\0Comment\0Hello")],
        extra_after=[(b"tIME", struct.pack(">HBBBBB", 2024, 5, 17, 12, 30, 45)),
                     (b"tEXt", b"After\0data")])
    add("1x1", Img(1, 1, 2, 8, [[10, 200, 30]]))
    add("wide 3000x2", gradient_img(3000, 2, 2, 8, rng))
    add("tall 2x3000", gradient_img(2, 3000, 0, 8, rng))
    add("bKGD gray-looking rgb",
        Img(16, 16, 2, 8, [[(x * 16 + y) % 256 for x in range(16) for _ in range(3)]
                           for y in range(16)]),
        extra_before=[(b"bKGD", bytes([0, 128, 0, 128, 0, 128]))])
    return cases


# ---------------------------------------------------------------------------
# helpers for running


def run(*args, expect=0, cwd=None):
    cmd = [ZRPNG, *map(str, args)]
    proc = subprocess.run(cmd, capture_output=True, timeout=300, cwd=cwd)
    out = (proc.stdout + proc.stderr).decode("utf-8", "replace").strip()
    check(proc.returncode == expect,
          f"exit code {proc.returncode}, expected {expect}: {out[:300]}")
    return out


def read(path):
    with open(path, "rb") as f:
        return f.read()


def write(path, data):
    with open(path, "wb") as f:
        f.write(data)


def no_temp_files(d):
    left = [n for n in os.listdir(d) if "zrtmp" in n]
    check(not left, f"temporary files left behind: {left}")


def to_bkgd_meaning(info, bkgd):
    """The background colour as RGBA16-ish colour for comparison."""
    ctype, depth = info["ctype"], info["depth"]
    if ctype == 3:
        r, g, b = info["plte"][bkgd[0]]
        return (r * 257, g * 257, b * 257)
    scale = 65535 // ((1 << depth) - 1)
    if ctype in (0, 4):
        v = struct.unpack(">H", bkgd[:2])[0] * scale
        return (v, v, v)
    r, g, b = struct.unpack(">HHH", bkgd[:6])
    return (r * scale, g * scale, b * scale)


def compare(before, after):
    """Checks pixels, chunks and size between two PNG byte strings."""
    w1, h1, p1, i1 = decode_png(before)
    w2, h2, p2, i2 = decode_png(after)
    check((w1, h1) == (w2, h2), "dimensions changed")
    check(p1 == p2, "pixels differ")
    check(i2["interlace"] == 0, "output is interlaced")
    check(len(after) <= len(before), f"output larger: {len(before)} -> {len(after)}")
    skip = {b"IHDR", b"IDAT", b"IEND", b"PLTE", b"tRNS", b"bKGD"}
    a = [(t, d) for t, d in i1["chunks"] if t not in skip]
    b = [(t, d) for t, d in i2["chunks"] if t not in skip]
    check(a == b, f"ancillary chunks differ: {[t for t, _ in a]} vs {[t for t, _ in b]}")
    # Order relative to IDAT must be kept.
    seen = lambda info: [t for i, (t, _) in enumerate(info["chunks"])
                         if t != b"IDAT" or info["chunks"][i - 1][0] != b"IDAT"]
    check([t for t in seen(i1) if t not in (b"PLTE", b"tRNS")]
          == [t for t in seen(i2) if t not in (b"PLTE", b"tRNS")],
          "chunk order changed")
    k1 = dict(i1["chunks"]).get(b"bKGD")
    k2 = dict(i2["chunks"]).get(b"bKGD")
    check((k1 is None) == (k2 is None), "bKGD presence changed")
    if k1 is not None:
        check(to_bkgd_meaning(i1, k1) == to_bkgd_meaning(i2, k2), "bKGD meaning changed")
    return i1, i2


# ---------------------------------------------------------------------------
# test cases


def case_roundtrip(name, data):
    def fn(d):
        path = os.path.join(d, "in.png")
        write(path, data)
        run("-i", 2, path)
        no_temp_files(d)
        after = read(path)
        compare(data, after)
        # A second run leaves the file unchanged.
        run("-i", 2, path)
        check(read(path) == after, "second run changed the file")
        no_temp_files(d)
    return fn


def case_dry_run(d):
    data = encode_png(gradient_img(40, 40, 6, 8, random.Random(1), noise=0, levels=[0, 255]))
    path = os.path.join(d, "a.png")
    write(path, data)
    out = run("-n", "-i", 2, path)
    check(read(path) == data, "dry run modified the file")
    check("dry run" in out, "dry run not reported")
    no_temp_files(d)


def case_output(d):
    data = encode_png(gradient_img(40, 40, 6, 8, random.Random(2), noise=0, levels=[0, 255]))
    src = os.path.join(d, "a.png")
    dst = os.path.join(d, "sub", "b.png")
    os.makedirs(os.path.dirname(dst))
    write(src, data)
    run("-i", 2, "-o", dst, src)
    check(read(src) == data, "input modified with -o")
    compare(data, read(dst))
    no_temp_files(d)
    no_temp_files(os.path.dirname(dst))
    # --output with two inputs is a usage error.
    run("-o", dst, src, src, expect=1)


def case_keep_time(d):
    data = encode_png(gradient_img(40, 40, 6, 8, random.Random(3), noise=0, levels=[0, 255]))
    path = os.path.join(d, "a.png")
    write(path, data)
    old = time.time() - 86400 * 400
    os.utime(path, (old, old))
    run("-i", 2, "-k", path)
    check(len(read(path)) < len(data), "file not recompressed")
    check(abs(os.stat(path).st_mtime - old) < 2, "mtime not kept")
    # Without -k the mtime moves.
    data2 = encode_png(gradient_img(40, 40, 6, 8, random.Random(4), noise=0, levels=[0, 255]))
    path2 = os.path.join(d, "b.png")
    write(path2, data2)
    os.utime(path2, (old, old))
    run("-i", 2, path2)
    check(abs(os.stat(path2).st_mtime - old) > 3600, "mtime unexpectedly kept without -k")


def refusal(name_data):
    def fn(d):
        for i, data in enumerate(name_data):
            path = os.path.join(d, f"bad{i}.png")
            write(path, data)
            run("-i", 2, path, expect=2)
            check(read(path) == data, f"input {i} was modified")
        no_temp_files(d)
    return fn


def bad_inputs():
    base = encode_png(gradient_img(20, 20, 2, 8, random.Random(5)))
    # CRC error in IDAT.
    crc = bytearray(base)
    crc[-20] ^= 0x55
    # Truncated.
    trunc = base[:len(base) // 2]
    # APNG: acTL after IHDR.
    pos = 8 + 12 + 13
    apng = base[:pos] + chunk(b"acTL", struct.pack(">II", 1, 0)) + base[pos:]
    unknown = base[:pos] + chunk(b"abCD", b"xyz") + base[pos:]
    critical = base[:pos] + chunk(b"ABCD", b"xyz") + base[pos:]
    return [bytes(crc), trunc, apng, unknown, critical, b"", b"hello, this is not a PNG\n",
            b"\x89PNG\r\n\x1a\n"]


def case_multiple_files(d):
    datas = []
    for i in range(3):
        data = encode_png(gradient_img(30, 30, 6, 8, random.Random(i), noise=0, levels=[0, 255]))
        write(os.path.join(d, f"f{i}.png"), data)
        datas.append(data)
    bad = os.path.join(d, "bad.png")
    write(bad, b"garbage")
    run("-i", 2, "-j", 2, *[os.path.join(d, f"f{i}.png") for i in range(3)], bad, expect=2)
    for i in range(3):
        compare(datas[i], read(os.path.join(d, f"f{i}.png")))
    check(read(bad) == b"garbage", "bad file modified")


def case_not_smaller(d):
    # A file that is already optimal stays byte-identical.
    data = encode_png(Img(1, 1, 0, 8, [[7]]))
    path = os.path.join(d, "tiny.png")
    write(path, data)
    run("-i", 2, path)
    first = read(path)
    check(len(first) <= len(data), "grew")
    run("-i", 2, path)
    check(read(path) == first, "changed on second run")


def main():
    global ZRPNG, WORKDIR
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--zrpng", required=True)
    ap.add_argument("--workdir", required=True)
    args = ap.parse_args()
    ZRPNG = os.path.abspath(args.zrpng)
    WORKDIR = os.path.abspath(args.workdir)
    shutil.rmtree(WORKDIR, ignore_errors=True)
    os.makedirs(WORKDIR)

    cases = [(f"roundtrip: {n}", case_roundtrip(n, data)) for n, data in make_cases()]
    cases += [
        ("dry run", case_dry_run),
        ("--output", case_output),
        ("--keep-time", case_keep_time),
        ("refused inputs (corrupt, APNG, unknown chunks, non-PNG)", refusal(bad_inputs())),
        ("several files, one failing", case_multiple_files),
        ("already optimal file", case_not_smaller),
    ]
    failed = 0
    start = time.time()
    for i, (name, fn) in enumerate(cases):
        d = os.path.join(WORKDIR, f"case{i:02d}")
        os.makedirs(d)
        t0 = time.time()
        try:
            fn(d)
            print(f"PASS  {name} ({time.time() - t0:.1f}s)")
        except Fail as e:
            failed += 1
            print(f"FAIL  {name}: {e}")
        except Exception as e:  # noqa: BLE001
            failed += 1
            print(f"FAIL  {name}: unexpected {type(e).__name__}: {e}")
            traceback.print_exc()
        sys.stdout.flush()
    print(f"{len(cases) - failed}/{len(cases)} passed in {time.time() - start:.1f}s")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
