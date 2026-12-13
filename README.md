# High-Performance Persistent Key-Value Store

A lightweight, thread-safe, persistent key-value storage engine in C++17, built incrementally milestone by milestone.

## Current Status: Milestone 1 — Basic In-Memory Storage Engine

Implemented in Milestone 1:
- Project directory structure (`include/`, `src/`, `tests/`, `data/`, `benchmarks/`, `CMakeLists.txt`, `README.md`)
- `kvstore::KVStore` (`include/kvstore/kv_store.hpp`, `src/kv_store.cpp`):
  - `Put(key, value)` — insert or overwrite an entry
  - `Get(key)` — retrieve value as `std::optional<std::string>`
  - `Delete(key)` — remove an entry if present
  - `Size()` — return the number of stored keys
  - Thread-safe concurrent reads (`std::shared_lock`) and exclusive writes (`std::unique_lock`) via `std::shared_mutex`
- Interactive CLI (`src/main.cpp`) supporting `PUT`, `GET`, `DELETE`, `SIZE`, `HELP`, `EXIT`
- GoogleTest unit tests (`tests/kv_store_test.cpp`)

Not yet implemented (planned for later milestones):
- Write-Ahead Logging (WAL) & crash recovery
- LRU cache eviction
- TTL-based expiration & background cleanup
- Background WAL compaction

## Project Structure

```text
HighPerfKVStore/
├── benchmarks/             # Performance benchmarks (upcoming)
├── data/                   # Persistent WAL / data directory (upcoming)
├── include/
│   └── kvstore/
│       └── kv_store.hpp    # Public KVStore engine header
├── src/
│   ├── kv_store.cpp        # KVStore implementation
│   └── main.cpp            # Interactive CLI executable
├── tests/
│   └── kv_store_test.cpp   # GoogleTest unit & concurrency tests
├── CMakeLists.txt
└── README.md
```

## Build & Test Instructions (Windows / CMake)

Prerequisites:
- CMake >= 3.16
- A C++17 compiler (MSVC / Visual Studio Build Tools, Clang, or MinGW-w64 GCC)
- GoogleTest (installed locally via `find_package(GTest)` or fetched automatically by CMake `FetchContent` if network access is available)

Configure, build, and run tests:

```powershell
cmake -S . -B build
cmake --build build --config Release
ctest --test-dir build --output-on-failure -C Release
```

Run the interactive CLI:

```powershell
.\build\Release\kvstore_cli.exe
```
(Or `.\build\kvstore_cli.exe` on single-config generators such as Ninja or MinGW Makefiles.)
