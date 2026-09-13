#pragma once
#include <string>
#include <list>
#include <unordered_map>
#include <utility>
#include <optional>
#include <vector>
#include <chrono>

struct CacheEntry {
    std::string value;
    // Max time point. If steady_clock::max(), it means the key never expires.
    std::chrono::steady_clock::time_point expiryTime;
};

class LRUCache {
private:
    size_t maxCapacity;
    // Doubly linked list tracking access order: <Key, CacheEntry>
    std::list<std::pair<std::string, CacheEntry>> itemList;
    std::unordered_map<std::string, std::list<std::pair<std::string, CacheEntry>>::iterator> cacheMap;

    // Helper to check if a specific node has aged past the current time
    bool isExpired(const CacheEntry& entry) const {
        if (entry.expiryTime == std::chrono::steady_clock::time_point::max()) {
            return false;
        }
        return std::chrono::steady_clock::now() > entry.expiryTime;
    }

public:
    explicit LRUCache(size_t capacity) : maxCapacity(capacity) {}

    std::optional<std::string> get(const std::string& key) {
        auto it = cacheMap.find(key);
        if (it == cacheMap.end()) {
            return std::nullopt;
        }

        // Lazy Eviction Strategy: Check age before returning it
        if (isExpired(it->second->second)) {
            itemList.erase(it->second);
            cacheMap.erase(it);
            return std::nullopt;
        }

        itemList.splice(itemList.begin(), itemList, it->second);
        return it->second->second.value;
    }

    void put(const std::string& key, const std::string& value, std::chrono::steady_clock::time_point expiry) {
        auto it = cacheMap.find(key);
        if (it != cacheMap.end()) {
            it->second->second.value = value;
            it->second->second.expiryTime = expiry;
            itemList.splice(itemList.begin(), itemList, it->second);
            return;
        }

        if (itemList.size() >= maxCapacity) {
            std::string oldestKey = itemList.back().first;
            cacheMap.erase(oldestKey);
            itemList.pop_back();
        }

        itemList.emplace_front(key, CacheEntry{value, expiry});
        cacheMap[key] = itemList.begin();
    }

    bool remove(const std::string& key) {
        auto it = cacheMap.find(key);
        if (it == cacheMap.end()) {
            return false;
        }
        itemList.erase(it->second);
        cacheMap.erase(it);
        return true;
    }

    // Exports only live, unexpired entries for compaction
    std::vector<std::pair<std::string, CacheEntry>> getAllLiveElements() {
        std::vector<std::pair<std::string, CacheEntry>> elements;
        auto now = std::chrono::steady_clock::now();
        
        auto it = itemList.begin();
        while (it != itemList.end()) {
            if (isExpired(it->second)) {
                auto toErase = it;
                ++it;
                cacheMap.erase(toErase->first);
                itemList.erase(toErase);
            } else {
                elements.push_back(*it);
                ++it;
            }
        }
        return elements;
    }
};