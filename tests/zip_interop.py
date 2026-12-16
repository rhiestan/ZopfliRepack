# SPDX-License-Identifier: MIT
"""Interoperability tests for zrzip.

Builds a set of ZIP archives with Python's zipfile module (and hand-made bytes
where zipfile cannot produce the case), recompresses copies with zrzip and
checks the results with zipfile (and `unzip -t` when it is available): same
members, names, contents, timestamps, attributes and comments, valid CRCs, and
the special behaviours (stored mimetype, prefixes, Zip64, encrypted members,
dry runs, failures leaving the input untouched, ...).

Usage: zip_interop.py --zrzip PATH --workdir DIR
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
import zipfile
import zlib

ZRZIP = ""
WORKDIR = ""
UNZIP = shutil.which("unzip")


class Fail(Exception):
    pass


def check(cond, message):
    if not cond:
        raise Fail(message)


# ---------------------------------------------------------------------------
# helpers


def run_zrzip(*args, expect=0):
    cmd = [ZRZIP, "-i", "3", *map(str, args)]
    proc = subprocess.run(cmd, capture_output=True, timeout=300)
    out = (proc.stdout + proc.stderr).decode("utf-8", "replace").strip()
    check(proc.returncode == expect,
          f"exit code {proc.returncode}, expected {expect}: {out[:300]}")
    return out


def strip_zip64_extra(extra):
    """Removes the Zip64 extra field (id 1), which zrzip may add or drop."""
    out = b""
    pos = 0
    while pos + 4 <= len(extra):
        hid, size = struct.unpack_from("<HH", extra, pos)
        if pos + 4 + size > len(extra):
            break
        if hid != 1:
            out += extra[pos:pos + 4 + size]
        pos += 4 + size
    return out + extra[pos:]


def snapshot(path):
    members = []
    with zipfile.ZipFile(path) as zf:
        for info in zf.infolist():
            data = b"" if info.is_dir() else zf.read(info)
            members.append({
                "name": info.filename,
                "data": data,
                "date_time": info.date_time,
                "comment": info.comment,
                "external_attr": info.external_attr,
                "extra": strip_zip64_extra(info.extra),
                "compress_type": info.compress_type,
                "flag_bits": info.flag_bits,
                "header_offset": info.header_offset,
                "compress_size": info.compress_size,
            })
        return {"members": members, "comment": zf.comment}


def compare(before, after, *, same_method=()):
    check(len(before["members"]) == len(after["members"]),
          f"member count {len(before['members'])} -> {len(after['members'])}")
    for i, (a, b) in enumerate(zip(before["members"], after["members"])):
        for key in ("name", "date_time", "comment", "external_attr", "extra"):
            check(a[key] == b[key], f"member {i} ({a['name']!r}): {key} changed: "
                                    f"{a[key]!r} -> {b[key]!r}")
        check(a["data"] == b["data"], f"member {i} ({a['name']!r}): contents changed")
        if a["name"] in same_method:
            check(a["compress_type"] == b["compress_type"],
                  f"member {a['name']!r}: method {a['compress_type']} -> {b['compress_type']}")
    check(before["comment"] == after["comment"],
          f"archive comment changed: {before['comment']!r} -> {after['comment']!r}")


def validate(path, *, unzip_codes=(0,)):
    with zipfile.ZipFile(path) as zf:
        bad = zf.testzip()
        check(bad is None, f"testzip reports bad member {bad!r}")
    if UNZIP:
        proc = subprocess.run([UNZIP, "-tqq", str(path)], capture_output=True, timeout=300)
        check(proc.returncode in unzip_codes,
              f"unzip -tqq exit {proc.returncode}: "
              f"{(proc.stdout + proc.stderr).decode('utf-8', 'replace')[:300]}")


def recompress_and_check(src, *, same_method=(), unzip_codes=(0,), must_shrink=False,
                         extra_args=(), name="out.zip"):
    """Runs zrzip in place on a copy of `src`; returns (before, after, path)."""
    before = snapshot(src)
    work = os.path.join(os.path.dirname(src), name)
    shutil.copyfile(src, work)
    in_size = os.path.getsize(work)
    run_zrzip(*extra_args, work)
    out_size = os.path.getsize(work)
    check(out_size <= in_size, f"output grew: {in_size} -> {out_size}")
    if must_shrink:
        check(out_size < in_size, f"output did not shrink: {in_size} -> {out_size}")
    after = snapshot(work)
    compare(before, after, same_method=same_method)
    validate(work, unzip_codes=unzip_codes)
    return before, after, work


def read_file(path):
    with open(path, "rb") as f:
        return f.read()


def write_file(path, data):
    with open(path, "wb") as f:
        f.write(data)


def text_blob(n, seed=1):
    rnd = random.Random(seed)
    words = ["alpha", "beta", "gamma", "delta", "zip", "deflate", "archive", "stream", "\n"]
    return " ".join(rnd.choice(words) for _ in range(n)).encode()


def binary_blob(n, seed=2):
    rnd = random.Random(seed)
    # semi-compressible: random bytes from a small alphabet with runs
    out = bytearray()
    while len(out) < n:
        out += bytes([rnd.randrange(16)]) * rnd.randrange(1, 6)
    return bytes(out[:n])


def local_header_at(data, offset):
    sig, ver, flags, method = struct.unpack_from("<IHHH", data, offset)
    check(sig == 0x04034B50, f"no local header signature at {offset}")
    nlen, elen = struct.unpack_from("<HH", data, offset + 26)
    return flags, method, offset + 30 + nlen + elen, nlen, elen


def raw_zip(entries, comment=b""):
    """Builds a ZIP from (name, flags, method, crc, payload, usize) tuples."""
    body = b""
    cd = b""
    for name, flags, method, crc, payload, usize in entries:
        nb = name.encode()
        off = len(body)
        body += struct.pack("<IHHHHHIIIHH", 0x04034B50, 20, flags, method, 0, 0x21, crc,
                            len(payload), usize, len(nb), 0) + nb + payload
        cd += struct.pack("<IHHHHHHIIIHHHHHII", 0x02014B50, 20, 20, flags, method, 0, 0x21,
                          crc, len(payload), usize, len(nb), 0, 0, 0, 0, 0, off) + nb
    end = struct.pack("<IHHHHIIH", 0x06054B50, 0, 0, len(entries), len(entries), len(cd),
                      len(body), len(comment)) + comment
    return body + cd + end


class NoSeek:
    """A writable stream that cannot seek or tell."""

    def __init__(self, f):
        self.f = f

    def write(self, b):
        return self.f.write(b)

    def flush(self):
        self.f.flush()

    def tell(self):
        raise OSError("not seekable")

    def seek(self, *a):
        raise OSError("not seekable")

    def seekable(self):
        return False


# ---------------------------------------------------------------------------
# cases


def case_mixed(d):
    src = os.path.join(d, "in.zip")
    with zipfile.ZipFile(src, "w") as zf:
        zf.writestr("a.txt", text_blob(5000), zipfile.ZIP_STORED)
        zf.writestr("b.bin", binary_blob(30000), zipfile.ZIP_DEFLATED, compresslevel=1)
        zf.writestr("sub/c.txt", text_blob(8000, 3), zipfile.ZIP_DEFLATED, compresslevel=1)
        zf.writestr("d.dat", os.urandom(3000), zipfile.ZIP_STORED)
        zf.writestr("e.dat", os.urandom(3000), zipfile.ZIP_DEFLATED, compresslevel=1)
    recompress_and_check(src, must_shrink=True)


def case_dir_empty(d):
    src = os.path.join(d, "in.zip")
    with zipfile.ZipFile(src, "w") as zf:
        di = zipfile.ZipInfo("somedir/", (2020, 5, 17, 12, 30, 40))
        di.external_attr = (0o40755 << 16) | 0x10
        zf.writestr(di, b"")
        ei = zipfile.ZipInfo("somedir/empty.txt", (2021, 1, 2, 3, 4, 6))
        ei.external_attr = 0o100644 << 16
        zf.writestr(ei, b"", zipfile.ZIP_DEFLATED)
        zf.writestr("somedir/full.txt", text_blob(2000), zipfile.ZIP_DEFLATED, compresslevel=1)
    _, after, _ = recompress_and_check(src)
    check(after["members"][0]["name"] == "somedir/", "directory entry lost")


def case_utf8(d):
    src = os.path.join(d, "in.zip")
    with zipfile.ZipFile(src, "w") as zf:
        for i, name in enumerate(["café.txt", "日本語/テスト.txt",
                                  "файл.txt", "plain.txt"]):
            zi = zipfile.ZipInfo(name, (2019, 3, 4 + i, 5, 6, 8))
            zi.comment = f"comment {i} éè".encode("utf-8")
            zi.external_attr = 0o100600 << 16
            zi.compress_type = zipfile.ZIP_DEFLATED
            if i == 3:
                zi.extra = struct.pack("<HH4s", 0xCAFE, 4, b"data")
            zf.writestr(zi, text_blob(1500, i), compresslevel=1)
        zf.comment = "archive comment üö".encode("utf-8")
    _, after, _ = recompress_and_check(src)
    check(after["members"][3]["extra"] == struct.pack("<HH4s", 0xCAFE, 4, b"data"),
          "custom extra field lost")


def case_epub(d):
    src = os.path.join(d, "in.zip")
    with zipfile.ZipFile(src, "w") as zf:
        zf.writestr("mimetype", b"application/epub+zip", zipfile.ZIP_STORED)
        zf.writestr("META-INF/container.xml", text_blob(300), zipfile.ZIP_DEFLATED,
                    compresslevel=1)
        zf.writestr("OEBPS/content.opf", text_blob(3000), zipfile.ZIP_DEFLATED, compresslevel=1)
    _, after, work = recompress_and_check(src, same_method=("mimetype",))
    check(after["members"][0]["name"] == "mimetype", "mimetype is not the first member")
    check(after["members"][0]["compress_type"] == zipfile.ZIP_STORED, "mimetype not stored")
    data = read_file(work)
    check(data[:4] == b"PK\x03\x04", "file does not start with a local header")
    flags, method, data_off, nlen, _ = local_header_at(data, 0)
    check(not flags & 8, f"mimetype local header has data descriptor flag (flags={flags:#x})")
    check(method == 0, "mimetype local header method is not stored")
    check(data[30:30 + nlen] == b"mimetype", "first local header is not mimetype")
    check(data[data_off:data_off + 20] == b"application/epub+zip", "mimetype payload wrong")


def case_nonseekable(d):
    src = os.path.join(d, "in.zip")
    with open(src, "wb") as f:
        with zipfile.ZipFile(NoSeek(f), "w") as zf:
            zf.writestr("one.txt", text_blob(4000), zipfile.ZIP_DEFLATED, compresslevel=1)
            zf.writestr("two.txt", text_blob(4000, 5), zipfile.ZIP_STORED)
            with zf.open("three.bin", "w") as w:
                w.write(binary_blob(20000))
    data = read_file(src)
    flags = local_header_at(data, 0)[0]
    check(flags & 8, "test setup: input has no data descriptor flag")
    recompress_and_check(src, must_shrink=True)


def case_force_zip64(d):
    src = os.path.join(d, "in.zip")
    with zipfile.ZipFile(src, "w", zipfile.ZIP_DEFLATED, compresslevel=1) as zf:
        with zf.open("z1.txt", "w", force_zip64=True) as w:
            w.write(text_blob(6000))
        with zf.open("z2.bin", "w", force_zip64=True) as w:
            w.write(binary_blob(10000))
        zf.writestr("normal.txt", text_blob(1000, 9))
    recompress_and_check(src, must_shrink=True)


def case_many_members(d):
    src = os.path.join(d, "in.zip")
    n = 70000
    with zipfile.ZipFile(src, "w", zipfile.ZIP_STORED) as zf:
        for i in range(n):
            zf.writestr(f"f{i:05d}", b"x%d" % (i % 7))
    before = snapshot(src)
    check(len(before["members"]) == n, "setup: wrong member count")
    work = os.path.join(d, "out.zip")
    shutil.copyfile(src, work)
    run_zrzip("-q", work)
    after = snapshot(work)
    compare(before, after)
    check(os.path.getsize(work) <= os.path.getsize(src), "output grew")
    validate(work)
    # zip64 end records must have been written (or at least the count must be exact)
    data = read_file(work)
    check(b"PK\x06\x06" in data[-200:] or b"PK\x06\x07" in data[-200:],
          "no Zip64 end of central directory record")


def make_plain(path):
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED, compresslevel=1) as zf:
        zf.writestr("p1.txt", text_blob(4000), zipfile.ZIP_DEFLATED, compresslevel=1)
        zf.writestr("p2.txt", text_blob(4000, 4), zipfile.ZIP_STORED)
        zf.comment = b"stub test"


def case_prefix_unadjusted(d):
    plain = os.path.join(d, "plain.zip")
    make_plain(plain)
    prefix = os.urandom(5000)
    src = os.path.join(d, "in.zip")
    write_file(src, prefix + read_file(plain))
    _, _, work = recompress_and_check(src, unzip_codes=(0, 1))
    check(read_file(work)[:5000] == prefix, "prefix bytes changed")


def case_prefix_adjusted(d):
    prefix = bytes(random.Random(7).randrange(256) for _ in range(5000))
    src = os.path.join(d, "in.zip")
    write_file(src, prefix)
    with zipfile.ZipFile(src, "a", zipfile.ZIP_DEFLATED) as zf:
        zf.writestr("p1.txt", text_blob(4000), compresslevel=1)
        zf.writestr("p2.txt", text_blob(4000, 4), zipfile.ZIP_STORED)
        zf.comment = b"adjusted"
    check(read_file(src)[:5000] == prefix, "setup: prefix damaged")
    _, _, work = recompress_and_check(src, unzip_codes=(0, 1))
    check(read_file(work)[:5000] == prefix, "prefix bytes changed")


def case_unsupported_method(d):
    src = os.path.join(d, "in.zip")
    with zipfile.ZipFile(src, "w") as zf:
        zf.writestr("d1.txt", text_blob(3000), zipfile.ZIP_DEFLATED, compresslevel=1)
        zf.writestr("bz.txt", text_blob(3000, 6), zipfile.ZIP_BZIP2)
        zf.writestr("lz.txt", text_blob(3000, 7), zipfile.ZIP_LZMA)
        zf.writestr("d2.txt", text_blob(3000, 8), zipfile.ZIP_DEFLATED, compresslevel=1)
    before = snapshot(src)
    raw_before = read_file(src)
    # unzip builds often lack bzip2/lzma support (exit 81 or 82): accept that.
    _, after, work = recompress_and_check(src, same_method=("bz.txt", "lz.txt"),
                                          unzip_codes=(0, 81, 82))
    raw_after = read_file(work)
    for b, a in zip(before["members"], after["members"]):
        if b["name"] in ("bz.txt", "lz.txt"):
            _, _, off_b, _, _ = local_header_at(raw_before, b["header_offset"])
            _, _, off_a, _, _ = local_header_at(raw_after, a["header_offset"])
            check(raw_before[off_b:off_b + b["compress_size"]] ==
                  raw_after[off_a:off_a + a["compress_size"]],
                  f"{b['name']}: compressed data changed")


def case_encrypted(d):
    src = os.path.join(d, "in.zip")
    plain = text_blob(3000)
    comp = zlib.compressobj(1, zlib.DEFLATED, -15)
    cdata = comp.compress(plain) + comp.flush()
    payload = os.urandom(12) + os.urandom(200)
    write_file(src, raw_zip([
        ("plain.txt", 0, 8, zlib.crc32(plain), cdata, len(plain)),
        ("secret.bin", 1, 8, 0x12345678, payload, 1000),
        ("after.txt", 0, 0, zlib.crc32(b"hello"), b"hello", 5),
    ], comment=b"enc"))
    work = os.path.join(d, "out.zip")
    shutil.copyfile(src, work)
    run_zrzip(work)
    check(os.path.getsize(work) <= os.path.getsize(src), "output grew")
    with zipfile.ZipFile(work) as zf:
        infos = zf.infolist()
        check([i.filename for i in infos] == ["plain.txt", "secret.bin", "after.txt"],
              "member list changed")
        check(infos[1].flag_bits & 1, "encrypted flag lost")
        check(infos[1].compress_size == len(payload), "encrypted payload size changed")
        check(zf.comment == b"enc", "archive comment changed")
        check(zf.read("plain.txt") == plain and zf.read("after.txt") == b"hello",
              "other member contents changed")
        data = read_file(work)
        _, _, off, _, _ = local_header_at(data, infos[1].header_offset)
        check(data[off:off + len(payload)] == payload, "encrypted payload not byte-identical")


def case_dry_run(d):
    src = os.path.join(d, "in.zip")
    with zipfile.ZipFile(src, "w", zipfile.ZIP_DEFLATED, compresslevel=1) as zf:
        zf.writestr("a.txt", text_blob(6000))
    os.utime(src, (1_000_000_000, 1_000_000_000))
    before = read_file(src)
    mt = os.stat(src).st_mtime_ns
    run_zrzip("-n", src)
    check(read_file(src) == before, "dry run modified the file")
    check(os.stat(src).st_mtime_ns == mt, "dry run changed the mtime")
    check(sorted(os.listdir(d)) == ["in.zip"], f"dry run left files behind: {os.listdir(d)}")


def case_output(d):
    src = os.path.join(d, "in.zip")
    with zipfile.ZipFile(src, "w", zipfile.ZIP_DEFLATED, compresslevel=1) as zf:
        zf.writestr("a.txt", text_blob(6000))
        zf.writestr("b.txt", text_blob(6000, 2), zipfile.ZIP_STORED)
    before_bytes = read_file(src)
    before = snapshot(src)
    out = os.path.join(d, "sub_out.zip")
    run_zrzip("-o", out, src)
    check(read_file(src) == before_bytes, "input was modified with -o")
    check(os.path.exists(out), "output file not written")
    check(os.path.getsize(out) <= len(before_bytes), "output larger than input")
    compare(before, snapshot(out))
    validate(out)
    run_zrzip("-o", out, src, src, expect=1)


def case_keep_time(d):
    src = os.path.join(d, "in.zip")
    with zipfile.ZipFile(src, "w", zipfile.ZIP_DEFLATED, compresslevel=1) as zf:
        zf.writestr("a.txt", text_blob(6000))
    old = 1_000_000_000
    os.utime(src, (old, old))
    size = os.path.getsize(src)
    run_zrzip("-k", src)
    check(os.path.getsize(src) < size, "file did not shrink")
    check(int(os.stat(src).st_mtime) == old,
          f"mtime not kept: {os.stat(src).st_mtime} != {old}")
    os.utime(src, (old, old))
    snapshot(src)
    validate(src)


def case_corrupt(d):
    plain = os.path.join(d, "plain.zip")
    with zipfile.ZipFile(plain, "w", zipfile.ZIP_DEFLATED, compresslevel=1) as zf:
        zf.writestr("a.txt", text_blob(8000))
        zf.writestr("b.txt", text_blob(8000, 2))
    good = read_file(plain)
    variants = {}
    variants["truncated"] = good[:len(good) // 2]
    variants["truncated_eocd"] = good[:-10]
    variants["not_zip"] = b"this is certainly not a zip file\n" * 100
    variants["empty"] = b""
    # corrupt deflate data: flip bytes inside the first member's data
    with zipfile.ZipFile(plain) as zf:
        info = zf.infolist()[0]
    _, _, off, _, _ = local_header_at(good, info.header_offset)
    bad = bytearray(good)
    for k in range(off + 20, off + 60):
        bad[k] ^= 0xFF
    variants["bad_deflate"] = bytes(bad)
    # corrupt CRC in both local and central headers
    bad = bytearray(good)
    crc_local = info.header_offset + 14
    bad[crc_local] ^= 0x55
    cd = good.find(b"PK\x01\x02")
    bad[cd + 16] ^= 0x55
    variants["bad_crc"] = bytes(bad)
    for name, content in variants.items():
        p = os.path.join(d, name + ".zip")
        write_file(p, content)
        mt = os.stat(p).st_mtime_ns
        try:
            run_zrzip(p, expect=2)
        except Fail as e:
            raise Fail(f"{name}: {e}")
        check(read_file(p) == content, f"{name}: file modified")
        check(os.stat(p).st_mtime_ns == mt, f"{name}: mtime changed")
        leftovers = [f for f in os.listdir(d) if "zrtmp" in f]
        check(not leftovers, f"{name}: temp file left behind: {leftovers}")


def case_twice(d):
    src = os.path.join(d, "in.zip")
    with zipfile.ZipFile(src, "w", zipfile.ZIP_DEFLATED, compresslevel=1) as zf:
        zf.writestr("a.txt", text_blob(8000))
        zf.writestr("b.bin", binary_blob(20000))
    before = snapshot(src)
    run_zrzip(src)
    first = read_file(src)
    check(len(first) < os.path.getsize(src) + 1, "unexpected")
    os.utime(src, (1_000_000_000, 1_000_000_000))
    mt = os.stat(src).st_mtime_ns
    out = run_zrzip(src)
    check(read_file(src) == first, "second run changed the file")
    check(os.stat(src).st_mtime_ns == mt, "second run replaced the file (mtime changed)")
    check("not smaller" in out, f"second run did not report 'not smaller': {out!r}")
    compare(before, snapshot(src))
    validate(src)


CASES = [
    ("1 mixed stored/deflated", case_mixed),
    ("2 directory entry and empty file", case_dir_empty),
    ("3 utf-8 names, comments", case_utf8),
    ("4 epub mimetype first", case_epub),
    ("5 non-seekable (data descriptors)", case_nonseekable),
    ("6 force_zip64 members", case_force_zip64),
    ("7 70000 members (zip64 end records)", case_many_members),
    ("8a prefix, offsets not adjusted", case_prefix_unadjusted),
    ("8b prefix, offsets adjusted", case_prefix_adjusted),
    ("9 unsupported methods copied", case_unsupported_method),
    ("10 encrypted member copied", case_encrypted),
    ("11 dry run", case_dry_run),
    ("12 -o output", case_output),
    ("13 -k keep time", case_keep_time),
    ("14 corrupt inputs exit 2", case_corrupt),
    ("15 second run unchanged", case_twice),
]


def main():
    global ZRZIP, WORKDIR
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--zrzip", required=True)
    ap.add_argument("--workdir", required=True)
    args = ap.parse_args()
    ZRZIP = os.path.abspath(args.zrzip)
    WORKDIR = os.path.abspath(args.workdir)
    shutil.rmtree(WORKDIR, ignore_errors=True)
    os.makedirs(WORKDIR)

    failed = 0
    start = time.time()
    for i, (name, fn) in enumerate(CASES):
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
    print(f"{len(CASES) - failed}/{len(CASES)} passed in {time.time() - start:.1f}s"
          f"{'' if UNZIP else ' (unzip not found, skipped)'}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
