# liballo 👋

`liballo` is a lightweight, extensible memory allocator library for C. It provides a unified interface for various memory management strategies, from simple standard library wrappers to arena, pool and buddy allocators.

The goals of the project, in order of priority, are to be **correct**, **simple** and **fast**.

## Usage Example

```c
#include <liballo/allo.h>

int main(void) {
    // Create a growable arena backed by the standard C allocator
    allo_t c_alloc;
    make_c_allocator(&c_alloc);
    allo_t arena;
    make_arena_allocator(&arena, &c_alloc, 4096);

    void *ptr = allo_alloc(&arena, 128);
    ptr = allo_realloc(&arena, ptr, 128, 256);
    allo_destroy(&arena);
    return 0;
}
```

## Getting Started

### Prerequisites

- [Meson](https://mesonbuild.com/) (>= 1.3.0)
- [Ninja](https://ninja-build.org/)
- A C11-compliant compiler (Clang recommended for best diagnostic support)

### Platforms

liballo is developed and tested on Linux, with GCC and Clang.

A freestanding build (no C library) is available on x86_64 Linux only. It does
not include the C, page, locking and general-purpose allocators:

```bash
meson setup build-freestanding -Dfreestanding=true -Dbenchmarks=false -Dexamples=false
ninja -C build-freestanding
```

### Building

```bash
# Setup the build directory
meson setup build

# Compile the library and tests
ninja -C build
```

The first setup downloads the benchmark framework; pass `-Dbenchmarks=false` to
skip it.

### Installing

```bash
# Install the library
meson install -C build

# Compile a program against it
cc app.c $(pkg-config --cflags --libs liballo)
```

### Running Tests

```bash
# Run all unit tests
meson test -C build
```

## Features

- **Unified Interface**: All allocators share the same `allo_t` structure and API.
- **Pluggable Architecture**: Easily chain allocators (e.g., an Arena backed by a Page allocator).
- **Multiple Allocator Types**:
  - **C Allocator**: A thin wrapper around `malloc` and `free`.
  - **Page Allocator**: Directly requests pages from the OS (`mmap`). Each allocation is page-aligned.
  - **Fixed Buffer Allocator**: A fast, linear allocator that operates on a pre-allocated memory block.
  - **Arena Allocator**: A growable region-based allocator that handles allocations in large blocks.
  - **Pool Allocator**: Manages fixed-size blocks with a free list for $O(1)$ allocation and deallocation. With a caller-supplied buffer, the block size must be a multiple of `_Alignof(max_align_t)`.
  - **Buddy Allocator**: A binary buddy allocator that minimizes fragmentation by splitting and merging power-of-two blocks.
  - **General-Purpose Allocator**: A ready-to-use allocator for requests of any size.
  - **Locking Wrapper**: A thread-safe wrapper that adds a mutex around any existing allocator.
  - **Fallback Allocator**: A compositor that tries a primary allocator first, then spills over to a secondary one. The primary must be able to tell which pointers it owns, so it cannot be the C allocator.
- **Containment API**: A tristate interface (`YES`, `NO`, `UNKNOWN`) to query if an allocator owns a specific pointer, enabling intelligent routing and realloc spillover.
- **Thread Safety**: Only the C allocator and the locking wrapper are safe to use from several threads.
- **No-Stdlib Support**: Can be compiled without the standard C library (see [Platforms](#platforms)).

## Advanced Testing & Verification

Correctness comes first, so `liballo` is checked with unit tests, sanitizers, Valgrind and fuzzing.

### Sanitizers and Valgrind

ASan and UBSan are exercised in CI; Clang builds can also use MSan.

```bash
# Configure and run a sanitized build
meson setup build-san -Db_sanitize=address,undefined -Db_lundef=false
meson test -C build-san
```

Valgrind must be run against a build that is **not** sanitized (ASan and
Valgrind cannot share a process):

```bash
meson setup build-valgrind -Dbuildtype=debug
meson test -C build-valgrind --wrapper valgrind
```

The test harness always enables `assert()` (it undefines `NDEBUG`), so the
suite stays effective even in `release` builds.

### Fuzzing (AFL++)

We provide a high-entropy fuzzing harness and an automation script for AFL++:

```bash
# 1. Setup the AFL++ build environment and seeds (needs afl-clang-lto)
./scripts/fuzz.sh

# 2. Start the fuzzer
AFL_I_DONT_CARE_ABOUT_MISSING_CRASHES=1 AFL_SKIP_CPUFREQ=1 \
afl-fuzz -i fuzz_in -o fuzz_out -t 5000+ -m none -- ./build-afl/tests/fuzz_allocator
```

The fuzzer includes **data integrity verification** using magic bytes to catch overlapping allocations and memory corruption bugs.

## License

MIT, see [LICENSE](LICENSE).
