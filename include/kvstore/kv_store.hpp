#pragma once

#include <cstddef>
#include <optional>
#include <shared_mutex>
#include <string>
#include <unordered_map>

namespace kvstore {

/**
 * @brief Thread-safe in-memory key-value storage engine (Milestone 1).
 *
 * Provides basic PUT, GET, DELETE, and SIZE operations backed by
 * std::unordered_map. Uses std::shared_mutex to allow concurrent readers
 * while serializing writers.
 *
 * Synchronization & Lock-Ordering Policy:
 * - Milestone 1 uses a single shared_mutex (`mutex_`) guarding `data_`.
 * - Read operations (`Get`, `Size`) acquire `std::shared_lock`.
 * - Mutating operations (`Put`, `Delete`) acquire `std::unique_lock`.
 * - No callbacks or external operations are invoked while holding `mutex_`.
 */
class KVStore {
public:
    KVStore() = default;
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

private:
    mutable std::shared_mutex mutex_;
    std::unordered_map<std::string, std::string> data_;
};

}  // namespace kvstore
