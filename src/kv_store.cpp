#include "kvstore/kv_store.hpp"

#include <mutex>
#include <new>
#include <stdexcept>
#include <utility>

namespace kvstore {

KVStore::KVStore() : KVStore(kDefaultCacheCapacity) {}

KVStore::KVStore(std::size_t cacheCapacity) : cache_(cacheCapacity) {}

KVStore::KVStore(std::filesystem::path walPath, std::size_t cacheCapacity)
    : cache_(cacheCapacity),
      wal_(std::make_unique<BinaryWriteAheadLog>(std::move(walPath))) {
    InitializeFromWal();
}

KVStore::KVStore(std::unique_ptr<IWriteAheadLog> wal, std::size_t cacheCapacity)
    : cache_(cacheCapacity), wal_(std::move(wal)) {
    if (wal_ != nullptr) {
        InitializeFromWal();
    }
}

void KVStore::InitializeFromWal() {
    std::unique_lock<detail::FairSharedMutex> lock(mutex_);
    std::unordered_map<std::string, std::string> recoveredData;

    const RecoveryStats stats =
        wal_->Recover([&recoveredData](WalOp op, const std::string& key, const std::string& value) {
            if (op == WalOp::kPut) {
                recoveredData.insert_or_assign(key, value);
            } else if (op == WalOp::kDelete) {
                recoveredData.erase(key);
            }
        });

    cache_.Clear();
    data_ = std::move(recoveredData);
    recoveryStats_ = stats;
}

void KVStore::ValidateKeyValue(const std::string& key, const std::string& value) {
    if (key.size() > kMaxKeySize) {
        throw std::invalid_argument("Key length exceeds maximum allowed size");
    }
    if (value.size() > kMaxValueSize) {
        throw std::invalid_argument("Value length exceeds maximum allowed size");
    }
}

bool KVStore::Put(const std::string& key, const std::string& value) {
    ValidateKeyValue(key, value);

    std::unique_lock<detail::FairSharedMutex> lock(mutex_);
    if (wal_ != nullptr) {
        wal_->AppendPut(key, value);
    }

    auto [it, inserted] = data_.insert_or_assign(key, value);
    (void)it;

    try {
        cache_.Put(key, value);
    } catch (...) {
        // Ensure a cache update failure cannot leave a stale value in cache_.
        cache_.Delete(key);
        throw;
    }

    return inserted;
}

std::optional<std::string> KVStore::Get(const std::string& key) const {
    std::shared_lock<detail::FairSharedMutex> lock(mutex_);
    if (auto cached = cache_.Get(key); cached.has_value()) {
        return cached;
    }

    const auto it = data_.find(key);
    if (it == data_.end()) {
        return std::nullopt;
    }

    try {
        cache_.Put(key, it->second);
    } catch (const std::bad_alloc&) {
        // Cache warming is best-effort; still return the authoritative value from data_.
    }
    return it->second;
}

bool KVStore::Delete(const std::string& key) {
    if (key.size() > kMaxKeySize) {
        throw std::invalid_argument("Key length exceeds maximum allowed size");
    }

    std::unique_lock<detail::FairSharedMutex> lock(mutex_);
    const auto it = data_.find(key);
    if (it == data_.end()) {
        return false;
    }

    if (wal_ != nullptr) {
        wal_->AppendDelete(key);
    }

    data_.erase(it);
    cache_.Delete(key);
    return true;
}

std::size_t KVStore::Size() const {
    std::shared_lock<detail::FairSharedMutex> lock(mutex_);
    return data_.size();
}

std::size_t KVStore::CacheSize() const {
    return cache_.Size();
}

std::size_t KVStore::CacheCapacity() const {
    return cache_.Capacity();
}

bool KVStore::IsCached(const std::string& key) const {
    std::shared_lock<detail::FairSharedMutex> lock(mutex_);
    return cache_.Contains(key);
}

void KVStore::SetCacheCapacity(std::size_t newCapacity) {
    std::unique_lock<detail::FairSharedMutex> lock(mutex_);
    cache_.SetCapacity(newCapacity);
}

CacheStats KVStore::GetCacheStats() const {
    return cache_.Stats();
}

}  // namespace kvstore
