#pragma once

#include <cstddef>
#include <cstdint>
#include <list>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

namespace kvstore {

inline constexpr std::size_t kMaxCacheCapacity = 16U * 1024U * 1024U;

struct CacheStats {
    std::uint64_t hits = 0;
    std::uint64_t misses = 0;
    std::uint64_t evictions = 0;
};

/**
 * @brief Thread-safe, bounded O(1) average-time Least Recently Used (LRU) cache.
 *
 * Uses a std::list to track recency order (front = MRU, back = LRU) paired with
 * a std::unordered_map mapping keys to list iterators for O(1) average-time
 * lookup, insertion, update, deletion, and eviction.
 *
 * Thread Safety:
 * - All public methods acquire `mutex_` internally.
 */
class LRUCache {
public:
    explicit LRUCache(std::size_t capacity);
    ~LRUCache() = default;

    LRUCache(const LRUCache&) = delete;
    LRUCache& operator=(const LRUCache&) = delete;
    LRUCache(LRUCache&&) = delete;
    LRUCache& operator=(LRUCache&&) = delete;

    /**
     * @brief Retrieves a cached value and promotes it to most-recently-used.
     * @return The cached value if present, or std::nullopt on a cache miss.
     */
    std::optional<std::string> Get(const std::string& key);

    /**
     * @brief Inserts or updates a key-value pair and marks it most-recently-used.
     *        Evicts the least-recently-used entry if at capacity.
     * @return true if a new key was inserted, false if updated or capacity is 0.
     */
    bool Put(const std::string& key, const std::string& value);

    /**
     * @brief Removes a key from the cache if present.
     * @return true if the key existed in the cache and was removed.
     */
    bool Delete(const std::string& key);

    /**
     * @brief Checks whether a key is currently cached without updating recency or stats.
     */
    bool Contains(const std::string& key) const;

    /**
     * @brief Removes all entries from the cache without resetting stats.
     */
    void Clear();

    /**
     * @brief Updates the maximum cache capacity, evicting LRU entries if needed.
     */
    void SetCapacity(std::size_t newCapacity);

    std::size_t Size() const;
    std::size_t Capacity() const;
    CacheStats Stats() const;

private:
    struct Entry {
        std::string key;
        std::string value;
    };

    void EvictLruLocked() noexcept;
    void ValidateCapacity(std::size_t capacity) const;

    mutable std::mutex mutex_;
    std::size_t capacity_;
    std::list<Entry> items_;
    std::unordered_map<std::string, std::list<Entry>::iterator> index_;
    CacheStats stats_{};
};

}  // namespace kvstore
