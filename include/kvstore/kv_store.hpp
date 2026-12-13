#pragma once

#include "kvstore/wal.hpp"

#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <shared_mutex>
#include <string>
#include <unordered_map>

namespace kvstore {

/**
 * @brief Thread-safe, WAL-backed persistent key-value storage engine.
 *
 * Provides PUT, GET, DELETE, and SIZE operations backed by std::unordered_map,
 * with optional Write-Ahead Logging (WAL) for crash-safe persistence across restarts.
 *
 * Write Ordering:
 * 1. Validate key/value constraints.
 * 2. Append operation to WAL and flush to disk (`FlushFileBuffers` / `fsync`).
 * 3. Update `data_` only after WAL persistence succeeds.
 *
 * Synchronization & Lock-Ordering Policy:
 * - `mutex_` protects `data_` and serializes writes across WAL + memory updates so
 *   on-disk WAL sequence order matches in-memory state transitions.
 * - Read operations (`Get`, `Size`) acquire `std::shared_lock`.
 * - Mutating operations (`Put`, `Delete`) acquire `std::unique_lock`.
 * - Lock order is always `KVStore::mutex_` -> `IWriteAheadLog` internal mutex.
 */
class KVStore {
public:
    /**
     * @brief Constructs an in-memory-only KVStore without WAL persistence.
     */
    KVStore() = default;

    /**
     * @brief Constructs a persistent KVStore backed by a binary WAL file at `walPath`.
     *        Automatically recovers existing valid records on startup.
     */
    explicit KVStore(std::filesystem::path walPath);

    /**
     * @brief Constructs a KVStore using a custom WAL implementation (e.g. for testing).
     *        If non-null, runs recovery on construction.
     */
    explicit KVStore(std::unique_ptr<IWriteAheadLog> wal);

    ~KVStore() = default;

    KVStore(const KVStore&) = delete;
    KVStore& operator=(const KVStore&) = delete;
    KVStore(KVStore&&) = delete;
    KVStore& operator=(KVStore&&) = delete;

    /**
     * @brief Inserts a new key-value pair or overwrites an existing key's value.
     * @param key The key to store.
     * @param value The value associated with the key.
     * @return true if a new key was inserted, false if an existing key was updated.
     */
    bool Put(const std::string& key, const std::string& value);

    /**
     * @brief Retrieves the value associated with the given key.
     * @param key The key to look up.
     * @return The value if present, or std::nullopt if the key does not exist.
     */
    std::optional<std::string> Get(const std::string& key) const;

    /**
     * @brief Removes a key-value pair from the store if it exists.
     * @param key The key to delete.
     * @return true if the key existed and was removed, false otherwise.
     */
    bool Delete(const std::string& key);

    /**
     * @brief Returns the total number of keys currently stored.
     */
    std::size_t Size() const;

    bool HasWal() const noexcept { return wal_ != nullptr; }
    const RecoveryStats& LastRecoveryStats() const noexcept { return recoveryStats_; }

private:
    void InitializeFromWal();
    static void ValidateKeyValue(const std::string& key, const std::string& value);

    mutable std::shared_mutex mutex_;
    std::unordered_map<std::string, std::string> data_;
    std::unique_ptr<IWriteAheadLog> wal_;
    RecoveryStats recoveryStats_{};
};

}  // namespace kvstore
