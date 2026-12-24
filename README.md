# High-Performance Persistent Key-Value Store

A lightweight, thread-safe, persistent key-value storage engine in C++17, built incrementally milestone by milestone.

## Current Status: Milestone 3 — O(1) LRU Cache + Binary WAL Persistence

Implemented:
- **Milestone 1 — Basic In-Memory Engine** (`include/kvstore/kv_store.hpp`, `src/kv_store.cpp`):
  - `Put(key, value)`, `Get(key)`, `Delete(key)`, `Size()` backed by `std::unordered_map`
  - Thread-safe concurrent reads (`std::shared_lock`) and exclusive writes (`std::unique_lock`) via `std::shared_mutex`
- **Milestone 2 — Binary WAL & Crash Recovery** (`include/kvstore/wal.hpp`, `src/wal.cpp`):
  - Binary WAL (`BinaryWriteAheadLog`) with explicit little-endian serialization (no raw struct dumps)
  - Monotonic 64-bit sequence numbers starting at `1` (persisted and resumed across restarts)
  - Dual IEEE CRC32 checksums (`header_crc32` + `payload_crc32`) for integrity validation
  - OS-level disk synchronization on every write (`FlushFileBuffers` on Windows, `fsync` + parent-dir `fsync` on new file creation on POSIX)
  - Strong write ordering: validate -> append & flush WAL -> update in-memory map
  - Startup recovery that replays valid `PUT`/`DELETE` records in sequence order, safely truncates incomplete trailing records caused by crashes mid-write, and rejects corrupted records
- **Milestone 3 — O(1) Average-Time LRU Cache** (`include/kvstore/lru_cache.hpp`, `src/lru_cache.cpp`):
  - Bounded `LRUCache` backed by `std::list` (MRU front, LRU back) and `std::unordered_map` (key -> list iterator) for O(1) average lookup, insertion, update, deletion, and LRU eviction
  - Configurable cache capacity via `KVStore(cacheCapacity)` and `KVStore(walPath, cacheCapacity)` (default `kDefaultCacheCapacity = 1024`), plus runtime `SetCacheCapacity`
  - Cache-aside integration in `KVStore::Get`: hits promote recency in O(1); misses fall back to `data_` and warm the cache without losing evicted keys from `data_` or WAL
  - Immediate cache update on `KVStore::Put` and invalidation on `KVStore::Delete` under exclusive `KVStore::mutex_` so stale cached values are never served
  - Cache statistics (`hits`, `misses`, `evictions`) via `GetCacheStats()` and CLI `STATS` command
  - GoogleTest unit & concurrency tests (`tests/kv_store_test.cpp`, `tests/wal_test.cpp`, `tests/lru_cache_test.cpp`)

Not yet implemented (planned for later milestones):
- TTL-based expiration & background cleanup
- Background WAL compaction

## LRU Cache & Concurrency Architecture

- **Data Structure**: `LRUCache` stores `{key, value}` nodes in `std::list<Entry>` (`items_`) and iterators in `std::unordered_map<std::string, std::list<Entry>::iterator>` (`index_`). Every operation (`Get`, `Put`, `Delete`, eviction) performs at most one hash lookup/update and O(1) list splice/erase.
- **Zero Stale Reads**:
  - `KVStore::Put` validates -> persists & flushes WAL -> updates `data_` -> updates `cache_` (if `cache_.Put` throws, `cache_.Delete(key)` removes any prior entry).
  - `KVStore::Delete` validates -> persists & flushes WAL -> erases from `data_` -> invalidates `cache_`.
  - `KVStore::Get` holds `std::shared_lock<std::shared_mutex>` across cache check, `data_` fallback, and cache population so concurrent writes cannot interleave a stale cache fill.
- **Deadlock-Free, Starvation-Free Lock Hierarchy**:
  - `KVStore` uses a fair shared/exclusive mutex (`detail::FairSharedMutex`) so continuous readers cannot starve writers on Linux `pthread_rwlock_t` and queued readers receive a turn after writers complete.
  - Lock order is strictly `KVStore::mutex_` -> `{ IWriteAheadLog::mutex_, LRUCache::mutex_ }`.
  - `IWriteAheadLog` and `LRUCache` never acquire `KVStore::mutex_` or each other's mutexes.

## WAL Architecture & Binary Record Format

Every WAL record is serialized with explicit little-endian framing (30-byte header followed by variable-length payload):

| Offset | Size (bytes) | Field | Description |
|---|---:|---|---|
| `0` | 4 | `magic` | `0x4C57564B` (`"KVWL"` in little-endian) |
| `4` | 1 | `version` | Format version (`1`) |
| `5` | 1 | `op_type` | `1` = `PUT`, `2` = `DELETE` |
| `6` | 8 | `seq_num` | Monotonically increasing sequence number (`>= 1`) |
| `14` | 4 | `key_len` | Key length in bytes |
| `18` | 4 | `val_len` | Value length in bytes (`0` for `DELETE`) |
| `22` | 4 | `header_crc32` | CRC32 over header bytes `[0..22)` |
| `26` | 4 | `payload_crc32` | CRC32 over `key` + `value` bytes |
| `30` | `key_len` | `key` | Raw key bytes |
| `30 + key_len` | `val_len` | `value` | Raw value bytes |

## Project Structure

```text
HighPerfKVStore/
├── benchmarks/             # Performance benchmarks (upcoming)
├── data/                   # Default persistent WAL directory
├── include/
│   └── kvstore/
│       ├── kv_store.hpp    # Public KVStore engine header
│       ├── lru_cache.hpp   # Bounded O(1) LRU cache header
│       └── wal.hpp         # Binary WAL interface & implementation header
├── src/
│   ├── kv_store.cpp        # KVStore implementation + WAL + LRU integration
│   ├── lru_cache.cpp       # O(1) LRU cache implementation
│   ├── main.cpp            # Interactive CLI executable
│   └── wal.cpp             # Binary WAL serialization, OS flush, and recovery
├── tests/
│   ├── kv_store_test.cpp   # Core in-memory & concurrency unit tests
│   ├── lru_cache_test.cpp  # LRU cache & KVStore cache integration tests
│   └── wal_test.cpp        # WAL persistence, recovery, corruption & failure tests
├── CMakeLists.txt
└── README.md
```

## Build & Test Instructions

### Linux / Ubuntu (GCC / Clang)

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DKVSTORE_BUILD_TESTS=ON
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure
```

### Windows (Visual Studio / MSVC)

```powershell
cmake -S . -B build
cmake --build build --config Debug
ctest --test-dir build --output-on-failure -C Debug
```

Run the interactive CLI (defaults to `data/kvstore.wal` and cache capacity `1024`):

```powershell
.\build\Debug\kvstore_cli.exe [wal_path] [cache_capacity]
```
