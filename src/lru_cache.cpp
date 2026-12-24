#include "kvstore/lru_cache.hpp"

#include <stdexcept>
#include <utility>

namespace kvstore {

LRUCache::LRUCache(std::size_t capacity) : capacity_(capacity) {
    ValidateCapacity(capacity_);
    if (capacity_ > 0U) {
        index_.reserve(capacity_);
    }
}

std::optional<std::string> LRUCache::Get(const std::string& key) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = index_.find(key);
    if (it == index_.end()) {
        ++stats_.misses;
        return std::nullopt;
    }

    ++stats_.hits;
    items_.splice(items_.begin(), items_, it->second);
    return it->second->value;
}

bool LRUCache::Put(const std::string& key, const std::string& value) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (capacity_ == 0U) {
        return false;
    }

    const auto it = index_.find(key);
    if (it != index_.end()) {
        it->second->value = value;
        items_.splice(items_.begin(), items_, it->second);
        return false;
    }

    if (items_.size() >= capacity_) {
        EvictLruLocked();
    }

    items_.push_front(Entry{key, value});
    try {
        index_.emplace(items_.front().key, items_.begin());
    } catch (...) {
        items_.pop_front();
        throw;
    }
    return true;
}

bool LRUCache::Delete(const std::string& key) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = index_.find(key);
    if (it == index_.end()) {
        return false;
    }

    items_.erase(it->second);
    index_.erase(it);
    return true;
}

bool LRUCache::Contains(const std::string& key) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return index_.find(key) != index_.end();
}

void LRUCache::Clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    index_.clear();
    items_.clear();
}

void LRUCache::SetCapacity(std::size_t newCapacity) {
    std::lock_guard<std::mutex> lock(mutex_);
    ValidateCapacity(newCapacity);
    if (newCapacity > capacity_ && newCapacity > index_.bucket_count()) {
        index_.reserve(newCapacity);
    }
    capacity_ = newCapacity;
    while (items_.size() > capacity_) {
        EvictLruLocked();
    }
}

std::size_t LRUCache::Size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return items_.size();
}

std::size_t LRUCache::Capacity() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return capacity_;
}

CacheStats LRUCache::Stats() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return stats_;
}

void LRUCache::EvictLruLocked() noexcept {
    if (items_.empty()) {
        return;
    }
    index_.erase(items_.back().key);
    items_.pop_back();
    ++stats_.evictions;
}

void LRUCache::ValidateCapacity(std::size_t capacity) const {
    if (capacity > kMaxCacheCapacity || capacity > index_.max_size()) {
        throw std::length_error("LRU cache capacity exceeds maximum supported limit");
    }
}

}  // namespace kvstore
