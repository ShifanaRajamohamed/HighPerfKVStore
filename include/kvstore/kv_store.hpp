#pragma once

#include "kvstore/lru_cache.hpp"
#include "kvstore/wal.hpp"

#include <condition_variable>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <unordered_map>

namespace kvstore {

inline constexpr std::size_t kDefaultCacheCapacity = 1024U;

namespace detail {

/**
 * @brief Starvation-free shared/exclusive mutex.
 *
 * Unlike glibc's default reader-preferred pthread_rwlock_t behind std::shared_mutex,
 * this lock prevents newly arriving readers from cutting ahead of waiting writers
 * while granting queued readers a turn after a writer completes.
 */
class FairSharedMutex {
public:
    FairSharedMutex() = default;
    ~FairSharedMutex() = default;

    FairSharedMutex(const FairSharedMutex&) = delete;
    FairSharedMutex& operator=(const FairSharedMutex&) = delete;

    void lock() {
        std::unique_lock<std::mutex> lock(mtx_);
        ++waitingWriters_;
        writersCv_.wait(lock, [this]() {
            return !activeWriter_ && activeReaders_ == 0 && !readersTurn_;
        });
        --waitingWriters_;
        activeWriter_ = true;
    }

    void unlock() {
        std::unique_lock<std::mutex> lock(mtx_);
        activeWriter_ = false;
        if (waitingReaders_ > 0) {
            readersTurn_ = true;
            readersCv_.notify_all();
        } else if (waitingWriters_ > 0) {
            writersCv_.notify_one();
        }
    }

    void lock_shared() {
        std::unique_lock<std::mutex> lock(mtx_);
        ++waitingReaders_;
        readersCv_.wait(lock, [this]() {
            return !activeWriter_ && (readersTurn_ || waitingWriters_ == 0);
        });
        --waitingReaders_;
        ++activeReaders_;
        if (waitingReaders_ == 0) {
            readersTurn_ = false;
        }
    }

    void unlock_shared() {
        std::unique_lock<std::mutex> lock(mtx_);
        --activeReaders_;
        if (activeReaders_ == 0) {
            readersTurn_ = false;
            if (waitingWriters_ > 0) {
                writersCv_.notify_one();
            } else if (waitingReaders_ > 0) {
                readersCv_.notify_all();
            }
        }
    }

private:
    std::mutex mtx_;
    std::condition_variable readersCv_;
    std::condition_variable writersCv_;
    std::size_t activeReaders_ = 0;
    std::size_t waitingReaders_ = 0;
    std::size_t waitingWriters_ = 0;
    bool activeWriter_ = false;
    bool readersTurn_ = false;
};

}  // namespace detail

/**
 * @brief Thread-safe, WAL-backed persistent key-value storage engine with an O(1) LRU cache.
 *
 * Provides PUT, GET, DELETE, and SIZE operations backed by std::unordered_map,
 * an integrated bounded LRUCache for fast reads, and optional Write-Ahead Logging
 * (WAL) for crash-safe persistence across restarts.
 *
 * Write Ordering:
 * 1. Validate key/value constraints.
 * 2. Append operation to WAL and flush to disk (`FlushFileBuffers` / `fsync`).
 * 3. Update `data_` only after WAL persistence succeeds.
 * 4. Update or invalidate `cache_` so stale values are never served.
 *
 * Synchronization & Lock-Ordering Policy:
 * - `mutex_` protects `data_` and serializes writes across WAL, `data_`, and `cache_`
 *   updates so on-disk WAL sequence order matches in-memory and cached state.
 * - Read operations (`Get`, `Size`, `IsCached`) acquire `std::shared_lock<detail::FairSharedMutex>`.
 * - Mutating operations (`Put`, `Delete`, `SetCacheCapacity`) acquire `std::unique_lock<detail::FairSharedMutex>`.
 * - Lock order is strictly `KVStore::mutex_` -> { `IWriteAheadLog::mutex_`, `LRUCache::mutex_` }.
 * - `IWriteAheadLog` and `LRUCache` never acquire each other's mutexes or `KVStore::mutex_`.
 */
class KVStore {
public:
    /**
     * @brief Constructs an in-memory-only KVStore with default cache capacity.
     */
    KVStore();

    /**
     * @brief Constructs an in-memory-only KVStore with a configurable cache capacity.
     */
    explicit KVStore(std::size_t cacheCapacity);

    /**
     * @brief Unambiguously constructs an in-memory-only KVStore from any integral
     *        cache capacity (e.g., `KVStore(0)` or `KVStore(128)`), preventing
     *        ambiguity with pointer/path constructors and rejecting negative values.
     */
    template <typename CapacityT,
              typename = std::enable_if_t<std::is_integral_v<CapacityT> &&
                                          !std::is_same_v<CapacityT, bool> &&
                                          !std::is_same_v<CapacityT, std::size_t>>>
    explicit KVStore(CapacityT cacheCapacity)
        : KVStore(CheckedCacheCapacity(cacheCapacity)) {}

    /**
     * @brief Constructs a persistent KVStore backed by a binary WAL file at `walPath`.
     *        Automatically recovers existing valid records on startup.
     */
    explicit KVStore(std::filesystem::path walPath,
                     std::size_t cacheCapacity = kDefaultCacheCapacity);

    /**
     * @brief Constructs a KVStore using a custom WAL implementation (e.g. for testing).
     *        If non-null, runs recovery on construction.
     */
    explicit KVStore(std::unique_ptr<IWriteAheadLog> wal,
                     std::size_t cacheCapacity = kDefaultCacheCapacity);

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
     *        Checks the LRU cache first and falls back to `data_` on a miss.
     * @param key The key to look up.
     * @return The value if present, or std::nullopt if the key does not exist.
     */
    std::optional<std::string> Get(const std::string& key) const;

    /**
     * @brief Removes a key-value pair from the store and invalidates its cache entry.
     * @param key The key to delete.
     * @return true if the key existed and was removed, false otherwise.
     */
    bool Delete(const std::string& key);

    /**
     * @brief Returns the total number of keys currently stored in the underlying map.
     */
    std::size_t Size() const;

    std::size_t CacheSize() const;
    std::size_t CacheCapacity() const;
    bool IsCached(const std::string& key) const;
    void SetCacheCapacity(std::size_t newCapacity);
    CacheStats GetCacheStats() const;

    bool HasWal() const noexcept { return wal_ != nullptr; }
    const RecoveryStats& LastRecoveryStats() const noexcept { return recoveryStats_; }

private:
    template <typename CapacityT>
    static std::size_t CheckedCacheCapacity(CapacityT capacity) {
        if constexpr (std::is_signed_v<CapacityT>) {
            if (capacity < 0) {
                throw std::invalid_argument("Cache capacity must be non-negative");
            }
        }
        return static_cast<std::size_t>(capacity);
    }

    void InitializeFromWal();
    static void ValidateKeyValue(const std::string& key, const std::string& value);

    mutable detail::FairSharedMutex mutex_;
    std::unordered_map<std::string, std::string> data_;
    mutable LRUCache cache_;
    std::unique_ptr<IWriteAheadLog> wal_;
    RecoveryStats recoveryStats_{};
};

}  // namespace kvstore
