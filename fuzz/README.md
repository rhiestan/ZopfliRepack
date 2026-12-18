# Fuzzing

Three fuzz targets cover the code that reads untrusted input, and the
compression engine:

| Target | What it does | What counts as a bug |
|---|---|---|
| `fuzz_png` | `decode_png`, then `optimize_png` on files that decode | any crash or sanitizer report; a decodable file that fails to optimise; a result with different pixels |
| `fuzz_zip` | `read_archive`, then `recompress_archive` | any crash or sanitizer report; a rewritten archive that fails `verify_rewritten` |
| `fuzz_deflate` | compresses the input (first byte picks engine options) | any crash or sanitizer report; output that does not decompress to the input |

## Running with libFuzzer (Clang, Linux or macOS)

```sh
cmake -S . -B build/fuzz -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
  -DZR_SANITIZE=ON -DZR_FUZZ_ENGINE=libfuzzer -DZR_BUILD_FUZZERS=ON -DZR_BUILD_TESTS=OFF
cmake --build build/fuzz --target fuzz_png
mkdir -p work && cp fuzz/corpus/png/* work/
build/fuzz/fuzz/fuzz_png work -dict=fuzz/png.dict -fork=8 -max_total_time=600 -max_len=65536 -rss_limit_mb=4096
```

Use `-max_len=4096` for `fuzz_deflate`: compressing is slow, and short
inputs already reach every code path through the option byte.

The [Fuzz workflow](../.github/workflows/fuzz.yml) runs every target for two
minutes on each push and pull request and for 30 minutes every Sunday,
keeping the grown corpus in the Actions cache.

## Seeds and regressions

- `corpus/<target>/`: seed inputs, written by `make_seeds.py` (small,
  deterministic, generated here; no third-party files).
- `png.dict`, `zip.dict`: libFuzzer dictionaries (chunk names, record signatures).
- `regressions/<target>/`: inputs that once found a bug. Add the crashing
  input here when fixing a bug.

Without libFuzzer (`ZR_FUZZ_ENGINE=standalone`, the default) the targets are
built with every compiler and CTest replays both directories through them, so
the seeds and regressions run as tests on every platform.
