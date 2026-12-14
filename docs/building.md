# Building and testing

Until v1.1 this was the Build and test section of the [README](../README.md).

Requires GCC 13+ or Clang 18+, CMake 3.25+ and Ninja.

```bash
cmake --preset debug && cmake --build --preset debug && ctest --preset debug
cmake --preset asan-ubsan && cmake --build --preset asan-ubsan && ctest --preset asan-ubsan
```

| Preset | Use |
| --- | --- |
| `debug` | Development; expensive invariant checks on |
| `asan-ubsan` | AddressSanitizer + UndefinedBehaviorSanitizer; run before every commit |
| `release` | `-O2`, for benchmarks |
| `release-native` | `-O2 -march=native` |
| `release-o3`, `release-lto`, `release-all` | `-O3`; link-time optimisation; `-O3 -march=native` with LTO (Stage 3 measured none as faster than `-O2`) |
| `tsan` | ThreadSanitizer, for the threaded tests: `setarch "$(uname -m)" -R ./build/tsan/tests/unit_tests "[spsc],[pipeline],[recovery],[snapshot]"` |
