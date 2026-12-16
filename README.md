# ZopfliRepack

[![CI](https://github.com/rhiestan/ZopfliRepack/actions/workflows/ci.yml/badge.svg)](https://github.com/rhiestan/ZopfliRepack/actions/workflows/ci.yml)

Two command-line tools that recompress files losslessly to the smallest DEFLATE
size, in the spirit of AdvanceCOMP's `advzip` and `advpng`, but focused
entirely on Zopfli-class optimal compression — and built to be fast:

* **`zrzip`** recompresses ZIP archives.
* **`zrpng`** recompresses PNG images.

Goals:

* **Smallest output.** Exhaustive, iterative optimal parsing and block splitting
  (the technique popularised by Zopfli), implemented from scratch.
* **Fast.** Multithreaded (across files, archive entries, blocks and PNG filter
  strategies) and SIMD-accelerated with runtime CPU dispatch via
  [Google Highway](https://github.com/google/highway).
* **Deterministic.** Identical output regardless of thread count or CPU.
* **Safe.** A file is only replaced if the result is smaller and has been verified
  by decompressing it.
* **Portable.** C++20; Windows, Linux and macOS; MSVC, GCC, Clang and AppleClang.

> **Status: early development.** `zrzip` and `zrpng` work and are tested on
> every platform; expect changes before a first release.

On the Canterbury corpus and a few other files (15 iterations), the output is
about 0.2% smaller than Zopfli's, 3.5x as fast on one thread and about 10x on
32 threads. The [Benchmark workflow](.github/workflows/bench.yml) measures this
on every push to `main`.

## Usage

```
zrzip [options] ARCHIVE...
zrpng [options] FILE...

  -i, --iterations N  optimisation iterations (default 15); more is smaller and slower
  -j, --threads N     worker threads (default 0 = all hardware threads)
  -o, --output PATH   write the result to PATH instead of replacing the input
  -n, --dry-run       compress and report, but do not write anything
      --no-verify     skip the decompression check before writing
  -k, --keep-time     keep the modification time of replaced files
  -q, --quiet         print errors only
  -v, --verbose       print details
  -h, --help          show this help
  -V, --version       show version information
```

## Building

Requirements: CMake 3.21+, a C++20 compiler (GCC 10+, Clang 12+, MSVC 2019 16.11+,
Xcode 13+) and network access on first configure (dependencies are fetched and
verified by SHA-256; see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)).

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

With Ninja, presets are available: `cmake --preset clang`, `gcc` or `msvc` (the
latter from a Visual Studio developer prompt), then `cmake --build --preset <name>`
and `ctest --preset <name>`.

## License

MIT — see [LICENSE](LICENSE). ZopfliRepack contains no code from Zopfli or
AdvanceCOMP.
