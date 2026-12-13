# High-Performance Persistent Key-Value Store

A lightweight, thread-safe, persistent key-value storage engine in C++17, built incrementally milestone by milestone.

## Current Status: Milestone 2 — Binary Write-Ahead Logging (WAL) & Recovery

Implemented:
- **Milestone 1 — Basic In-Memory Engine** (`include/kvstore/kv_store.hpp`, `src/kv_store.cpp`):
  - `Put(key, value)`, `Get(key)`, `Delete(key)`, `Size()` backed by `std::unordered_map`
  - Thread-safe concurrent reads (`std::shared_lock`) and exclusive writes (`std::unique_lock`) via `std::shared_mutex`
- **Milestone 2 — Binary WAL & Crash Recovery** (`include/kvstore/wal.hpp`, `src/wal.cpp`):
  - Binary WAL (`BinaryWriteAheadLog`) with explicit little-endian serialization (no raw struct dumps)
  - Monotonic 64-bit sequence numbers starting at `1` (persisted and resumed across restarts)
  - Dual IEEE CRC32 checksums (`header_crc32` + `payload_crc32`) for integrity validation
  - OS-level disk synchronization on every write (`FlushFileBuffers` on Windows, `fsync` on POSIX)
  - Strong write ordering: validate -> append & flush WAL -> update in-memory map
  - Startup recovery that replays valid `PUT`/`DELETE` records in sequence order, safely truncates incomplete trailing records caused by crashes mid-write, and rejects corrupted records
  - Interactive CLI (`src/main.cpp`) persisting to `data/kvstore.wal` (or custom path via CLI argument)
  - GoogleTest unit & concurrency tests (`tests/kv_store_test.cpp`, `tests/wal_test.cpp`)

Not yet implemented (planned for later milestones):
- LRU cache eviction
- TTL-based expiration & background cleanup
- Background WAL compaction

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

### Write Ordering & Synchronization
1. `KVStore::Put` / `KVStore::Delete` validates key/value limits before mutating state.
2. Acquires exclusive `KVStore::mutex_` so WAL sequence order matches in-memory state order.
3. `BinaryWriteAheadLog` serializes the record, writes it to the OS file handle, and calls `FlushFileBuffers` (Windows) or `fsync` (POSIX).
4. If the write or flush fails, any partial write is rolled back via file truncation, an exception is thrown, and the in-memory `std::unordered_map` remains unchanged.
5. Only after WAL persistence succeeds is the in-memory map updated.

### Startup Recovery
1. On construction, `KVStore(walPath)` opens/creates the WAL file via RAII and invokes `Recover`.
2. Each record's header CRC, magic, version, opcode, length bounds, monotonic sequence number, and payload CRC are verified before applying the operation to a staging map.
3. If an incomplete trailing record is detected at EOF (valid header prefix or valid header CRC with truncated payload), the trailing bytes are truncated (`SetEndOfFile` / `ftruncate`) and synced so subsequent appends remain cleanly aligned.
4. Any corrupted record (CRC mismatch, invalid magic/version/opcode, or sequence mismatch) throws `std::runtime_error` and is never silently accepted.

## Project Structure

```text
HighPerfKVStore/
├── benchmarks/             # Performance benchmarks (upcoming)
├── data/                   # Default persistent WAL directory
├── include/
│   └── kvstore/
│       ├── kv_store.hpp    # Public KVStore engine header
│       └── wal.hpp         # Binary WAL interface & implementation header
├── src/
│   ├── kv_store.cpp        # KVStore implementation + WAL integration
│   ├── main.cpp            # Interactive CLI executable
│   └── wal.cpp             # Binary WAL serialization, OS flush, and recovery
├── tests/
│   ├── kv_store_test.cpp   # Core in-memory & concurrency unit tests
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

Run the interactive CLI (defaults to `data/kvstore.wal`, or pass a custom WAL path):

```powershell
.\build\Debug\kvstore_cli.exe
```
