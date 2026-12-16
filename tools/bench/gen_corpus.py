# SPDX-License-Identifier: MIT
"""Generate a deterministic synthetic benchmark corpus.

The files imitate common kinds of data (prose, source code, logs, CSV, binary
records, bitmaps, images, machine code, random and highly repetitive data).
Output depends only on the seed, so every machine and Python 3 version produces
the same bytes. Nothing here is copied from third-party data.
"""
import argparse
import hashlib
import struct
from pathlib import Path

MASK = (1 << 64) - 1


class Rng:
    """SplitMix64: tiny, fast enough, and identical everywhere."""

    def __init__(self, seed):
        self.s = seed & MASK

    def next(self):
        self.s = (self.s + 0x9E3779B97F4A7C15) & MASK
        z = self.s
        z = ((z ^ (z >> 30)) * 0xBF58476D1CE4E5B9) & MASK
        z = ((z ^ (z >> 27)) * 0x94D049BB133111EB) & MASK
        return z ^ (z >> 31)

    def below(self, n):
        return self.next() % n

    def chance(self, num, den):
        return self.below(den) < num

    def pick(self, seq):
        return seq[self.below(len(seq))]

    def zipf_index(self, n):
        """Index in [0, n) with roughly 1/rank probability."""
        # Inverse of the harmonic CDF, approximated by exp(u * ln n).
        u = self.below(1 << 20) / float(1 << 20)
        return min(n - 1, int(n ** u) - 1)


def make_words(rng, count, syllables):
    words, seen = [], set()
    while len(words) < count:
        w = "".join(rng.pick(syllables) for _ in range(1 + rng.zipf_index(4)))
        if w not in seen:
            seen.add(w)
            words.append(w)
    return words


SYLLABLES = ["ta", "re", "on", "in", "er", "an", "th", "st", "al", "en", "ing", "ver",
             "com", "pro", "de", "si", "lo", "ma", "ne", "ri", "ca", "tion", "ly", "ed",
             "un", "ex", "per", "at", "or", "ble", "ment", "ra", "mo", "di", "ga", "pe"]


def prose(rng, size):
    words = make_words(rng, 6000, SYLLABLES)
    out, para = [], 0
    while sum(map(len, out)) < size:
        n = 6 + rng.below(18)
        sent = [words[rng.zipf_index(len(words))] for _ in range(n)]
        sent[0] = sent[0].capitalize()
        for i in range(1, n - 1):
            if rng.chance(1, 12):
                sent[i] += ","
        out.append(" ".join(sent) + rng.pick([".", ".", ".", "?", "!"]))
        para += 1
        out.append("\n\n" if para % (3 + rng.below(5)) == 0 else " ")
    return "".join(out)[:size].encode()


def source_code(rng, size):
    idents = make_words(rng, 400, ["get", "set", "buf", "len", "idx", "node", "next", "val",
                                   "count", "size", "ptr", "data", "tmp", "key", "flag"])
    types = ["int", "unsigned", "size_t", "char *", "struct node *", "double", "bool"]
    out = []
    fn = 0
    while sum(map(len, out)) < size:
        fn += 1
        name = f"{rng.pick(idents)}_{rng.pick(idents)}{fn}"
        args = ", ".join(f"{rng.pick(types)} {rng.pick(idents)}" for _ in range(rng.below(4)))
        lines = [f"/* {name}: {' '.join(rng.pick(idents) for _ in range(5))} */",
                 f"static {rng.pick(types)} {name}({args or 'void'})", "{"]
        depth = 1
        for _ in range(4 + rng.below(20)):
            ind = "    " * depth
            k = rng.below(6)
            a, b = rng.pick(idents), rng.pick(idents)
            if k == 0 and depth < 4:
                lines.append(f"{ind}for (size_t i = 0; i < {a}->{b}; ++i) {{")
                depth += 1
            elif k == 1 and depth < 4:
                lines.append(f"{ind}if ({a} != NULL && {a}->{b} > {rng.below(256)}) {{")
                depth += 1
            elif k == 2 and depth > 1:
                depth -= 1
                lines.append("    " * depth + "}")
            elif k == 3:
                lines.append(f"{ind}{a} = {b}({a}, {rng.below(4096)});")
            else:
                lines.append(f"{ind}{a}->{b} += {rng.pick(idents)}[i];")
        while depth > 1:
            depth -= 1
            lines.append("    " * depth + "}")
        lines.append(f"    return {rng.pick(idents)};")
        lines.append("}\n")
        out.append("\n".join(lines) + "\n")
    return "".join(out)[:size].encode()


def server_log(rng, size):
    paths = ["/", "/index.html", "/api/v1/items", "/api/v1/users", "/static/app.js",
             "/static/style.css", "/images/logo.png", "/login", "/search", "/favicon.ico"]
    agents = ["Mozilla/5.0 (X11; Linux x86_64)", "Mozilla/5.0 (Windows NT 10.0; Win64; x64)",
              "curl/8.5.0", "Mozilla/5.0 (Macintosh; Intel Mac OS X 14_2)", "Go-http-client/2.0"]
    ips = [f"10.{rng.below(256)}.{rng.below(256)}.{rng.below(256)}" for _ in range(300)]
    t = 1_700_000_000
    out = []
    while sum(map(len, out)) < size:
        t += rng.below(3)
        hh, mm, ss = (t // 3600) % 24, (t // 60) % 60, t % 60
        path = rng.pick(paths)
        if rng.chance(1, 3):
            path += f"?id={rng.below(100000)}"
        status = rng.pick([200, 200, 200, 200, 304, 404, 500, 301])
        out.append(f'{ips[rng.zipf_index(len(ips))]} - - [16/Dec/2026:{hh:02}:{mm:02}:{ss:02} +0000] '
                   f'"GET {path} HTTP/1.1" {status} {rng.below(50000)} "-" "{rng.pick(agents)}"\n')
    return "".join(out)[:size].encode()


def csv_table(rng, size):
    out = ["id,date,region,product,units,price,discount,total\n"]
    regions = ["north", "south", "east", "west", "central"]
    products = [f"P-{rng.below(10000):04}" for _ in range(60)]
    i = 0
    while sum(map(len, out)) < size:
        i += 1
        units = 1 + rng.zipf_index(200)
        cents = 99 + rng.below(20000)
        disc = rng.pick([0, 0, 0, 5, 10, 15])
        total = units * cents * (100 - disc) // 100
        out.append(f"{i},2026-{1 + rng.below(12):02}-{1 + rng.below(28):02},{rng.pick(regions)},"
                   f"{rng.pick(products)},{units},{cents // 100}.{cents % 100:02},{disc},"
                   f"{total // 100}.{total % 100:02}\n")
    return "".join(out)[:size].encode()


def binary_records(rng, size):
    """Fixed 32-byte records, like a spreadsheet or database dump."""
    out = bytearray()
    ident, stamp, value = 1000, 1_600_000_000, 50_000
    while len(out) < size:
        ident += 1
        stamp += rng.below(600)
        value = max(0, value + rng.below(201) - 100)
        out += struct.pack("<IIiHHdBBxxxxxx", ident, stamp, value, rng.below(16), rng.zipf_index(1000),
                           value / 8.0, rng.below(4), 0)
    return bytes(out[:size])


def bilevel_bitmap(rng, size, width=1728):
    """Packed 1-bit image with long runs, like a scanned page."""
    row_bytes = width // 8
    rows = size // row_bytes
    img = bytearray(rows * row_bytes)
    y = 40
    while y < rows - 40:
        if rng.chance(1, 6):  # blank gap between text lines
            y += 20 + rng.below(40)
            continue
        h = 10 + rng.below(8)
        x = 100 + rng.below(80)
        while x < width - 150:
            w = 4 + rng.below(40)
            glyph = [rng.next() for _ in range(h)]
            for dy in range(h):
                bits = glyph[dy]
                for dx in range(w):
                    if (bits >> (dx % 64)) & 1 and y + dy < rows:
                        px = x + dx
                        img[(y + dy) * row_bytes + px // 8] |= 0x80 >> (px % 8)
            x += w + 6 + (20 if rng.chance(1, 5) else 0)
        y += h + 8
    return bytes(img)


def rgb_image(rng, size, width=512):
    """Smooth gradients with blobs and mild noise, 8-bit RGB."""
    height = size // (width * 3)
    blobs = [(rng.below(width), rng.below(height), 20 + rng.below(120),
              rng.below(256), rng.below(256), rng.below(256)) for _ in range(24)]
    out = bytearray(width * height * 3)
    i = 0
    for y in range(height):
        for x in range(width):
            r, g, b = (x * 255) // width, (y * 255) // height, ((x + y) * 127) // (width + height)
            for bx, by, rad, br, bg, bb in blobs:
                if abs(x - bx) < rad and abs(y - by) < rad and (x - bx) ** 2 + (y - by) ** 2 < rad * rad:
                    r, g, b = (r + br) >> 1, (g + bg) >> 1, (b + bb) >> 1
            n = rng.next()
            out[i] = max(0, min(255, r + (n & 7) - 3))
            out[i + 1] = max(0, min(255, g + ((n >> 8) & 7) - 3))
            out[i + 2] = max(0, min(255, b + ((n >> 16) & 7) - 3))
            i += 3
    return bytes(out)


def machine_code(rng, size):
    """Fixed-width instruction words from a small opcode set, then a string table."""
    ops = [rng.below(1 << 8) for _ in range(40)]
    out = bytearray()
    code_size = size * 3 // 4
    while len(out) < code_size:
        op = ops[rng.zipf_index(len(ops))]
        rd, rs = rng.below(32), rng.below(32)
        imm = rng.zipf_index(4096) if rng.chance(2, 3) else rng.below(1 << 13)
        out += struct.pack(">I", (op << 24) | (rd << 19) | (rs << 14) | (imm & 0x3FFF))
    words = make_words(rng, 300, SYLLABLES)
    while len(out) < size:
        out += f"{rng.pick(words)}_{rng.pick(words)}\0".encode()
    return bytes(out[:size])


def random_bytes(rng, size):
    out = bytearray()
    while len(out) < size:
        out += struct.pack("<Q", rng.next())
    return bytes(out[:size])


def repetitive(rng, size):
    """Long repeats of a few blocks with sparse edits: exercises long matches."""
    blocks = [random_bytes(rng, 1000 + rng.below(4000)) for _ in range(6)]
    out = bytearray()
    while len(out) < size:
        blk = bytearray(rng.pick(blocks))
        for _ in range(rng.below(4)):
            blk[rng.below(len(blk))] = rng.below(256)
        out += blk
    return bytes(out[:size])


FILES = [
    ("prose.txt", prose, 600_000),
    ("source.c", source_code, 160_000),
    ("server.log", server_log, 700_000),
    ("sales.csv", csv_table, 400_000),
    ("records.bin", binary_records, 900_000),
    ("page.pbm1", bilevel_bitmap, 500_000),
    ("photo.rgb", rgb_image, 600_000),
    ("program.bin", machine_code, 250_000),
    ("random.bin", random_bytes, 64_000),
    ("repeats.bin", repetitive, 300_000),
]


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("out", help="output directory")
    ap.add_argument("--seed", type=int, default=20261216)
    args = ap.parse_args()
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    for i, (name, fn, size) in enumerate(FILES):
        data = fn(Rng(args.seed * 1000 + i), size)
        (out / name).write_bytes(data)
        print(f"{name:12} {len(data):8}  {hashlib.sha256(data).hexdigest()[:16]}")


if __name__ == "__main__":
    main()
