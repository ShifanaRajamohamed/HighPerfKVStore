#include "kvstore/kv_store.hpp"

#include <mutex>
#include <stdexcept>
#include <utility>

namespace kvstore {

KVStore::KVStore(std::filesystem::path walPath)
    : wal_(std::make_unique<BinaryWriteAheadLog>(std::move(walPath))) {
    InitializeFromWal();
}

KVStore::KVStore(std::unique_ptr<IWriteAheadLog> wal) : wal_(std::move(wal)) {
    if (wal_ != nullptr) {
        InitializeFromWal();
    }
}

void KVStore::InitializeFromWal() {
    std::unique_lock<std::shared_mutex> lock(mutex_);
    std::unordered_map<std::string, std::string> recoveredData;

    const RecoveryStats stats =
        wal_->Recover([&recoveredData](WalOp op, const std::string& key, const std::string& value) {
            if (op == WalOp::kPut) {
                recoveredData.insert_or_assign(key, value);
            } else if (op == WalOp::kDelete) {
                recoveredData.erase(key);
            }
        });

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

    std::unique_lock<std::shared_mutex> lock(mutex_);
    if (wal_ != nullptr) {
        wal_->AppendPut(key, value);
    }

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
    if (key.size() > kMaxKeySize) {
        throw std::invalid_argument("Key length exceeds maximum allowed size");
    }

    std::unique_lock<std::shared_mutex> lock(mutex_);
    const auto it = data_.find(key);
    if (it == data_.end()) {
        return false;
    }

    if (wal_ != nullptr) {
        wal_->AppendDelete(key);
    }

    data_.erase(it);
    return true;
}

std::size_t KVStore::Size() const {
    std::shared_lock<std::shared_mutex> lock(mutex_);
    return data_.size();
}

}  // namespace kvstore
