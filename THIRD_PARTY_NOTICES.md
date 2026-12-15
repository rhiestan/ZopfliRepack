# Third-party components

ZopfliRepack itself is MIT licensed (see `LICENSE`). Its compression engine is
an independent implementation; it contains no code from Zopfli or AdvanceCOMP.

The build fetches the following components (see `cmake/Dependencies.cmake`).
Binary distributions must carry their notices.

| Component | Version | License | Used for |
|---|---|---|---|
| [libdeflate](https://github.com/ebiggers/libdeflate) | 1.27 | MIT | Decompression (verification), CRC-32, Adler-32 |
| [Google Highway](https://github.com/google/highway) | 1.4.0 | BSD-3-Clause (dual-licensed Apache-2.0 / BSD-3-Clause; used under BSD-3-Clause) | Portable SIMD with runtime dispatch |
| [doctest](https://github.com/doctest/doctest) | 2.5.3 | MIT | Unit tests only (not part of the binaries) |
