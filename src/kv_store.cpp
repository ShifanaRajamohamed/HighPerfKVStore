#include "kvstore/kv_store.hpp"

#include <mutex>

namespace kvstore {

bool KVStore::Put(const std::string& key, const std::string& value) {
    std::unique_lock<std::shared_mutex> lock(mutex_);
    auto [it, inserted] = data_.insert_or_assign(key, value);
    (void)it;
    return inserted;
}

std::optional<std::string> KVStore::Get(const std::string& key) const {
    std::shared_lock<std::shared_mutex> lock(mutex_);
    const auto it = data_.find(key);
    if (it == data_.end()) {
        return std::nullopt;
    }
    return it->second;
}

bool KVStore::Delete(const std::string& key) {
    std::unique_lock<std::shared_mutex> lock(mutex_);
    return data_.erase(key) > 0;
}

std::size_t KVStore::Size() const {
    std::shared_lock<std::shared_mutex> lock(mutex_);
    return data_.size();
}

}  // namespace kvstore
