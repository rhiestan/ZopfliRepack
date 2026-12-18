# Security review of the input parsers

`zrpng` and `zrzip` read files from anywhere, so their parsers are written to
handle hostile input. This page records a review of the PNG reader against the
vulnerability history of libpng, the findings, and how the code is tested.

Reviewed: December 2026, against the 44 CVE entries listed on
<https://www.libpng.org/pub/png/libpng.html> (page dated 2 October 2026).

## Findings and fixes

| Finding | Severity | Status |
|---|---|---|
| Integer overflow in the image size: for widths and heights near 2^31 at 64 bits per pixel, `height * (row bytes + 1)` wrapped past 2^64. A 2 MB file then got a 64-byte pixel buffer and 8.5 GB rows written into it (heap buffer overflow, reproduced with AddressSanitizer). Same class as libpng CVE-2014-9495 and CAN-2004-0599. | Critical | Fixed: sizes are computed with overflow checks (`decode_pixels`); `unfilter_rows` also checks its input length. |
| Allocation by stated size: an IHDR claiming 10 GB of pixels, or a ZIP member claiming 4 GiB, was allocated in full before decompression could fail (memory exhaustion from a tiny file). Related to CVE-2011-3026. | High (DoS) | Fixed: decompression refuses sizes beyond DEFLATE's maximum ratio of 1032:1 before allocating. |
| Terminal escapes: a PNG chunk name with a bad CRC, or a ZIP member name, was printed raw, so a file could send control sequences to the terminal. | Low | Fixed: chunk names are validated before use; ZIP names and errors are escaped (`cli::printable`). |

Regression inputs for these are in `fuzz/regressions/`, and unit tests in
`tests/test_png.cpp`, `tests/test_zip.cpp` and `tests/test_deflate.cpp`.

## libpng CVEs by class

| libpng CVEs | Problem in libpng | ZopfliRepack |
|---|---|---|
| CVE-2014-9495, CAN-2004-0599 | Integer overflow in row or image size | Was vulnerable (see above); fixed. |
| CVE-2011-3026 | Allocation size not validated (decompressed chunk) | Unbounded allocation by stated size (see above); fixed. Ancillary compressed chunks (zTXt, iTXt, iCCP) are never decompressed. |
| CVE-2026-46675, CVE-2026-34757, CVE-2026-33416, CVE-2019-7317, CVE-2009-0040, CVE-2008-1382 | Use-after-free, freeing invalid or uninitialised pointers | Not applicable: all memory is owned by standard containers; no manual `free`, no zlib stream state kept across chunks. |
| CVE-2015-8126, CAN-2004-0597, CVE-2007-2445, CVE-2013-6954 | PLTE longer than the bit depth allows, tRNS longer than PLTE, tRNS with bad CRC, empty palette | Checked: PLTE must be 1..256 entries, a multiple of 3, and fit the bit depth; tRNS may not exceed the palette; palette images need PLTE; every chunk CRC is verified. |
| CVE-2025-64505, CVE-2026-25646, CVE-2026-33636 | Malformed palette index; quantisation; NEON palette expansion | Palette indices are checked against the palette after decoding; no quantisation or palette expansion exists. |
| CVE-2010-1205 | More image data than the header allows | Decompression must produce exactly the expected size and consume the whole stream. |
| CVE-2014-0333 | Hang on zero-length IDAT | Zero-length chunks are accepted and skipped; the chunk loop always advances. |
| CVE-2016-10087, CVE-2015-8540, CVE-2015-7981, CVE-2011-2692, CVE-2011-3048, CVE-2008-3964, CVE-2007-5266/5267/5268/5269, CVE-2006-5793, CAN-2004-0598, CVE-2011-3328 | Parsing of text, tIME, sCAL, sPLT, iCCP, cHRM and other ancillary chunks | Not applicable: ancillary chunks other than tRNS, bKGD and hIST are copied as opaque bytes; bKGD is range-checked before use. |
| CVE-2025-65018, CVE-2026-22695, CVE-2026-22801, CVE-2025-64506, CVE-2025-64720, CVE-2025-66293 | Simplified read/write API: caller row strides, compositing, 16-to-8-bit conversion | Not applicable: no such API; every row buffer is sized by the decoder. |
| CVE-2011-2690, CVE-2011-0408, CVE-2006-0481 | Wrong bytes per pixel in transforms | Format conversions write into buffers sized for the target format; the fuzzer checks that every optimised file decodes to the same pixels. |
| CVE-2006-3334, CVE-2011-3464, CVE-2011-2691 | Overflows in error-message formatting | Messages are `std::string`s. |
| CVE-2012-3386 | Build system (world-writable directory) | Not applicable. |

## Testing

- **Fuzzing**: `fuzz/` has libFuzzer targets for the PNG reader and
  optimiser, the ZIP reader and rewriter, and the compression engine, run with
  AddressSanitizer and UndefinedBehaviorSanitizer. Besides crashes they check
  results: optimised PNGs must have the same pixels, rewritten archives must
  pass `verify_rewritten`, compressed data must decompress to the input. The
  [Fuzz workflow](../.github/workflows/fuzz.yml) runs them on every push and
  weekly; see `fuzz/README.md`.
- **Sanitizers**: the CI runs all tests with ASan and UBSan (Clang).
- **Verification**: every result is decoded and compared with the original
  before it replaces a file.
