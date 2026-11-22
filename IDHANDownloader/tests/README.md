# Downloader tests

Build the `IDHANDownloaderTests` target. Enable `BUILD_IDHAN_DOWNLOADER` and
`IDHAN_DOWNLOADER_BUILD_TESTS` in your CMake profile if the target is missing.

In CLion, run or debug a test from the Google Test gutter icon. The fetch fixture
starts its own HTTP server on a free loopback port and stops it after each test.

To run just the fetch cases from a terminal:

```sh
cmake --build build/debug --target IDHANDownloaderTests
build/debug/IDHANDownloader/tests/IDHANDownloaderTests --gtest_filter='DownloaderFetch.*'
```

CTest also discovers the individual Google Test cases:

```sh
ctest --test-dir build/debug -R '^IDHANDownloader\.DownloaderFetch\.' --output-on-failure
```

## Fetch throughput benchmark

Build and run the separate `IDHANDownloaderFetchBenchmark` target in a Release
profile for throughput measurements. In CLion, select that target in a CMake
Application configuration. The executable also runs from a terminal.

```sh
cmake --build build/release --target IDHANDownloaderFetchBenchmark
build/release/IDHANDownloader/tests/IDHANDownloaderFetchBenchmark
```

The benchmark doubles the response size from 256 KiB through 512 MiB. It generates
one 512 MiB pseudorandom payload before timing and uses a prefix for each size.
Each run measures a loopback fetch through the JavaScript stream, verifies the
byte count, and discards chunks as they arrive. Output reports size in KiB,
median duration, and throughput in MiB/s. Pass an iteration count as the first
program argument to override the default of three.

Set `-DIDHAN_DOWNLOADER_BUFFER_KB=64` in CMake options to benchmark a 64 KiB
per-stream queue.
Each unit is 1024 bytes. The default queue size is 32 KiB.

## Standalone Python HTTP fixture

`http_fixture.py` can serve files for manual downloader experiments. It binds
to an ephemeral loopback port and stops when the context exits.

```python
from http_fixture import http_fixture

with http_fixture({"/file": "fixtures/4.png"}) as url:
    print(url + "/file")
```
