#include "kvstore/kv_store.hpp"
#include "kvstore/lru_cache.hpp"
#include "kvstore/wal.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace kvstore {
namespace {

class TempCacheWalDir {
public:
    explicit TempCacheWalDir(const std::string& name) {
        static std::atomic<std::uint64_t> counter{0};
        const auto id = counter.fetch_add(1, std::memory_order_relaxed);
        dir_ = std::filesystem::temp_directory_path() /
               ("highperf_kv_lru_test_" + name + "_" + std::to_string(id));
        std::filesystem::remove_all(dir_);
        std::filesystem::create_directories(dir_);
    }

    ~TempCacheWalDir() {
        std::error_code ec;
        std::filesystem::remove_all(dir_, ec);
    }

    std::filesystem::path File(const std::string& filename) const { return dir_ / filename; }

private:
    std::filesystem::path dir_;
};

class FailingCacheWal final : public IWriteAheadLog {
public:
    RecoveryStats Recover(const RecordCallback& onRecord) override {
        if (onRecord) {
            onRecord(WalOp::kPut, "k1", "initial");
        }
        RecoveryStats stats{};
        stats.recordsReplayed = 1;
        stats.lastSequenceNumber = 1;
        lastSeq_ = 1;
        return stats;
    }

    std::uint64_t AppendPut(const std::string&, const std::string&) override {
        if (failWrites_) {
            throw std::runtime_error("Simulated WAL PUT failure");
        }
        return ++lastSeq_;
    }

    std::uint64_t AppendDelete(const std::string&) override {
        if (failWrites_) {
            throw std::runtime_error("Simulated WAL DELETE failure");
        }
        return ++lastSeq_;
    }

    std::uint64_t LastSequenceNumber() const override { return lastSeq_; }
    std::uint64_t FileSizeBytes() const override { return 0; }

private:
    std::uint64_t lastSeq_ = 0;
    bool failWrites_ = true;
};

TEST(LRUCacheUnitTest, InsertAndRetrieveUpdatesStats) {
    LRUCache cache(3);
    EXPECT_EQ(cache.Capacity(), 3U);
    EXPECT_EQ(cache.Size(), 0U);
    EXPECT_FALSE(cache.Get("missing").has_value());

    EXPECT_TRUE(cache.Put("a", "1"));
    EXPECT_TRUE(cache.Put("b", "2"));
    EXPECT_EQ(cache.Size(), 2U);

    EXPECT_EQ(cache.Get("a"), std::optional<std::string>("1"));
    EXPECT_EQ(cache.Get("b"), std::optional<std::string>("2"));

    const auto stats = cache.Stats();
    EXPECT_EQ(stats.hits, 2U);
    EXPECT_EQ(stats.misses, 1U);
    EXPECT_EQ(stats.evictions, 0U);
}

TEST(LRUCacheUnitTest, UpdatingExistingKeyDoesNotEvictAndUpdatesRecency) {
    LRUCache cache(2);
    EXPECT_TRUE(cache.Put("a", "1"));
    EXPECT_TRUE(cache.Put("b", "2"));

    // Updating "a" should overwrite its value and promote it ahead of "b".
    EXPECT_FALSE(cache.Put("a", "1_updated"));
    EXPECT_EQ(cache.Size(), 2U);
    EXPECT_EQ(cache.Stats().evictions, 0U);

    // Inserting "c" must now evict "b" (the LRU entry), keeping "a" and "c".
    EXPECT_TRUE(cache.Put("c", "3"));
    EXPECT_EQ(cache.Size(), 2U);
    EXPECT_TRUE(cache.Contains("a"));
    EXPECT_FALSE(cache.Contains("b"));
    EXPECT_TRUE(cache.Contains("c"));
    EXPECT_EQ(cache.Get("a"), std::optional<std::string>("1_updated"));
    EXPECT_EQ(cache.Stats().evictions, 1U);
}

TEST(LRUCacheUnitTest, GetPromotesRecencyAndEvictsLeastRecentlyUsed) {
    LRUCache cache(2);
    cache.Put("a", "1");
    cache.Put("b", "2");

    // Access "a" so "b" becomes least recently used.
    ASSERT_EQ(cache.Get("a"), std::optional<std::string>("1"));

    cache.Put("c", "3");
    EXPECT_TRUE(cache.Contains("a"));
    EXPECT_FALSE(cache.Contains("b"));
    EXPECT_TRUE(cache.Contains("c"));
    EXPECT_FALSE(cache.Get("b").has_value());
}

TEST(LRUCacheUnitTest, DeleteRemovesEntryFromCache) {
    LRUCache cache(3);
    cache.Put("k1", "v1");
    cache.Put("k2", "v2");

    EXPECT_TRUE(cache.Delete("k1"));
    EXPECT_FALSE(cache.Delete("k1"));
    EXPECT_FALSE(cache.Contains("k1"));
    EXPECT_EQ(cache.Size(), 1U);
    EXPECT_FALSE(cache.Get("k1").has_value());
    EXPECT_EQ(cache.Get("k2"), std::optional<std::string>("v2"));
}

TEST(LRUCacheUnitTest, ZeroCapacityAndSetCapacityManagement) {
    LRUCache zeroCache(0);
    EXPECT_EQ(zeroCache.Capacity(), 0U);
    EXPECT_FALSE(zeroCache.Put("a", "1"));
    EXPECT_EQ(zeroCache.Size(), 0U);
    EXPECT_FALSE(zeroCache.Get("a").has_value());
    EXPECT_FALSE(zeroCache.Delete("a"));

    LRUCache cache(4);
    cache.Put("k1", "1");
    cache.Put("k2", "2");
    cache.Put("k3", "3");
    cache.Put("k4", "4");
    EXPECT_EQ(cache.Size(), 4U);

    // Shrinking capacity evicts the two oldest keys ("k1", "k2").
    cache.SetCapacity(2);
    EXPECT_EQ(cache.Capacity(), 2U);
    EXPECT_EQ(cache.Size(), 2U);
    EXPECT_FALSE(cache.Contains("k1"));
    EXPECT_FALSE(cache.Contains("k2"));
    EXPECT_TRUE(cache.Contains("k3"));
    EXPECT_TRUE(cache.Contains("k4"));
    EXPECT_EQ(cache.Stats().evictions, 2U);
}

TEST(LRUCacheUnitTest, SetCapacityFailurePreservesExistingCacheState) {
    LRUCache cache(2);
    cache.Put("k1", "v1");
    cache.Put("k2", "v2");

    EXPECT_THROW(cache.SetCapacity(kMaxCacheCapacity + 1U), std::length_error);
    EXPECT_THROW(cache.SetCapacity(std::numeric_limits<std::size_t>::max()), std::length_error);
    EXPECT_EQ(cache.Capacity(), 2U);
    EXPECT_EQ(cache.Size(), 2U);
    EXPECT_EQ(cache.Stats().evictions, 0U);
    EXPECT_TRUE(cache.Contains("k1"));
    EXPECT_TRUE(cache.Contains("k2"));
    EXPECT_EQ(cache.Get("k1"), std::optional<std::string>("v1"));
    EXPECT_EQ(cache.Get("k2"), std::optional<std::string>("v2"));

    EXPECT_THROW({ LRUCache invalidCache(kMaxCacheCapacity + 1U); }, std::length_error);
}

TEST(LRUCacheUnitTest, ConcurrentCacheAccessIsThreadSafe) {
    LRUCache cache(32);
    constexpr int kThreads = 4;
    constexpr int kIterations = 200;

    std::vector<std::thread> workers;
    for (int t = 0; t < kThreads; ++t) {
        workers.emplace_back([&cache, t, kIterations]() {
            for (int i = 0; i < kIterations; ++i) {
                const std::string key = "key_" + std::to_string((t * 17 + i) % 64);
                cache.Put(key, "val_" + std::to_string(i));
                (void)cache.Get(key);
                (void)cache.Contains(key);
                if (i % 7 == 0) {
                    cache.Delete(key);
                }
            }
        });
    }

    for (auto& worker : workers) {
        worker.join();
    }

    EXPECT_LE(cache.Size(), 32U);
    EXPECT_EQ(cache.Capacity(), 32U);
}

TEST(KVStoreCacheIntegrationTest, CacheMissRetrievesFromUnderlyingStorageAndWarmsCache) {
    KVStore store(std::size_t{2});
    store.Put("a", "1");
    store.Put("b", "2");
    store.Put("c", "3");  // Evicts "a" from the 2-entry cache; "a" stays in data_.

    EXPECT_EQ(store.Size(), 3U);
    EXPECT_EQ(store.CacheSize(), 2U);
    EXPECT_FALSE(store.IsCached("a"));
    EXPECT_TRUE(store.IsCached("b"));
    EXPECT_TRUE(store.IsCached("c"));

    // Cache miss on "a" must read "1" from underlying storage and re-insert into cache.
    const auto valA = store.Get("a");
    ASSERT_TRUE(valA.has_value());
    EXPECT_EQ(*valA, "1");
    EXPECT_TRUE(store.IsCached("a"));
    EXPECT_FALSE(store.IsCached("b"));  // "b" was LRU and evicted when "a" warmed.

    auto stats = store.GetCacheStats();
    EXPECT_EQ(stats.misses, 1U);
    EXPECT_EQ(stats.hits, 0U);
    EXPECT_EQ(stats.evictions, 2U);

    // Second lookup of "a" must be served directly as a cache hit.
    EXPECT_EQ(store.Get("a"), std::optional<std::string>("1"));
    stats = store.GetCacheStats();
    EXPECT_EQ(stats.hits, 1U);
    EXPECT_EQ(stats.misses, 1U);
}

TEST(KVStoreCacheIntegrationTest, PutUpdatesCachedValueWithoutReturningStaleData) {
    KVStore store(std::size_t{4});
    store.Put("user:1", "Alice");
    EXPECT_EQ(store.Get("user:1"), std::optional<std::string>("Alice"));
    EXPECT_EQ(store.GetCacheStats().hits, 1U);

    // Overwriting "user:1" must update the cache immediately.
    EXPECT_FALSE(store.Put("user:1", "Bob"));
    EXPECT_TRUE(store.IsCached("user:1"));
    EXPECT_EQ(store.Get("user:1"), std::optional<std::string>("Bob"));
    EXPECT_EQ(store.GetCacheStats().hits, 2U);
}

TEST(KVStoreCacheIntegrationTest, DeleteInvalidatesCachedEntry) {
    KVStore store(std::size_t{4});
    store.Put("session", "active");
    EXPECT_EQ(store.Get("session"), std::optional<std::string>("active"));
    EXPECT_TRUE(store.IsCached("session"));

    EXPECT_TRUE(store.Delete("session"));
    EXPECT_FALSE(store.IsCached("session"));
    EXPECT_FALSE(store.Get("session").has_value());
    EXPECT_EQ(store.Size(), 0U);
    EXPECT_EQ(store.CacheSize(), 0U);
}

TEST(KVStoreCacheIntegrationTest, ZeroCapacityCacheStillServesAllOperations) {
    KVStore store(std::size_t{0});
    EXPECT_EQ(store.CacheCapacity(), 0U);

    EXPECT_TRUE(store.Put("x", "10"));
    EXPECT_EQ(store.CacheSize(), 0U);
    EXPECT_FALSE(store.IsCached("x"));

    EXPECT_EQ(store.Get("x"), std::optional<std::string>("10"));
    EXPECT_EQ(store.GetCacheStats().misses, 1U);
    EXPECT_EQ(store.GetCacheStats().hits, 0U);

    EXPECT_TRUE(store.Delete("x"));
    EXPECT_FALSE(store.Get("x").has_value());
}

TEST(KVStoreCacheIntegrationTest, IntegralCapacityConstructionIsUnambiguous) {
    KVStore zeroStore(0);
    EXPECT_EQ(zeroStore.CacheCapacity(), 0U);
    zeroStore.Put("a", "1");
    EXPECT_EQ(zeroStore.CacheSize(), 0U);
    EXPECT_EQ(zeroStore.Get("a"), std::optional<std::string>("1"));

    KVStore intStore(2);
    EXPECT_EQ(intStore.CacheCapacity(), 2U);
    intStore.Put("a", "1");
    intStore.Put("b", "2");
    intStore.Put("c", "3");
    EXPECT_EQ(intStore.CacheSize(), 2U);

    EXPECT_THROW({ KVStore invalidStore(-1); }, std::invalid_argument);
}

TEST(KVStoreCacheIntegrationTest, ConcurrentStoreReadsWritesAndEvictionsStayConsistent) {
    KVStore store(std::size_t{16});
    constexpr int kWriters = 4;
    constexpr int kReaders = 4;
    constexpr int kKeysPerWriter = 100;

    std::atomic<bool> stopReaders{false};
    std::vector<std::thread> writers;
    std::vector<std::thread> readers;

    for (int w = 0; w < kWriters; ++w) {
        writers.emplace_back([&store, w, kKeysPerWriter]() {
            for (int i = 0; i < kKeysPerWriter; ++i) {
                const std::string key = "w" + std::to_string(w) + "_k" + std::to_string(i);
                store.Put(key, "v1");
                store.Put(key, "v2");
                if (i % 5 == 0) {
                    store.Delete(key);
                }
            }
        });
    }

    for (int r = 0; r < kReaders; ++r) {
        readers.emplace_back([&store, &stopReaders, r, kWriters, kKeysPerWriter]() {
            int iter = 0;
            while (!stopReaders.load(std::memory_order_relaxed)) {
                const int w = (r + iter) % kWriters;
                const int k = iter % kKeysPerWriter;
                const std::string key = "w" + std::to_string(w) + "_k" + std::to_string(k);
                const auto val = store.Get(key);
                if (val.has_value()) {
                    EXPECT_TRUE(*val == "v1" || *val == "v2");
                }
                ++iter;
            }
        });
    }

    for (auto& t : writers) {
        t.join();
    }
    stopReaders.store(true, std::memory_order_relaxed);
    for (auto& t : readers) {
        t.join();
    }

    EXPECT_LE(store.CacheSize(), 16U);
    std::size_t expectedSize = 0;
    for (int w = 0; w < kWriters; ++w) {
        for (int i = 0; i < kKeysPerWriter; ++i) {
            const std::string key = "w" + std::to_string(w) + "_k" + std::to_string(i);
            const auto val = store.Get(key);
            if (i % 5 == 0) {
                EXPECT_FALSE(val.has_value());
            } else {
                ASSERT_TRUE(val.has_value());
                EXPECT_EQ(*val, "v2");
                ++expectedSize;
            }
        }
    }
    EXPECT_EQ(store.Size(), expectedSize);
}

TEST(KVStoreCacheIntegrationTest, WalPersistenceAndRecoveryWorkWithBoundedCache) {
    TempCacheWalDir tmp("wal_lru");
    const auto walPath = tmp.File("store.wal");

    {
        KVStore store(walPath, 2);
        store.Put("k1", "v1");
        store.Put("k2", "v2");
        store.Put("k3", "v3");  // "k1" evicted from cache, still persisted in WAL.
        store.Put("k2", "v2_updated");
        store.Delete("k3");

        EXPECT_EQ(store.Size(), 2U);
        EXPECT_EQ(store.Get("k1"), std::optional<std::string>("v1"));
        EXPECT_EQ(store.Get("k2"), std::optional<std::string>("v2_updated"));
        EXPECT_FALSE(store.Get("k3").has_value());
    }

    {
        KVStore recovered(walPath, 2);
        EXPECT_EQ(recovered.LastRecoveryStats().recordsReplayed, 5U);
        EXPECT_EQ(recovered.Size(), 2U);
        EXPECT_EQ(recovered.CacheCapacity(), 2U);

        // Recovered entries are served from underlying storage on initial cache miss, then cached.
        EXPECT_EQ(recovered.Get("k1"), std::optional<std::string>("v1"));
        EXPECT_EQ(recovered.Get("k2"), std::optional<std::string>("v2_updated"));
        EXPECT_FALSE(recovered.Get("k3").has_value());

        EXPECT_EQ(recovered.GetCacheStats().misses, 3U);
        EXPECT_EQ(recovered.Get("k1"), std::optional<std::string>("v1"));
        EXPECT_EQ(recovered.GetCacheStats().hits, 1U);
    }
}

TEST(KVStoreCacheIntegrationTest, FailedWalWriteDoesNotPolluteCache) {
    auto wal = std::make_unique<FailingCacheWal>();
    KVStore store(std::move(wal), 4);

    ASSERT_EQ(store.Get("k1"), std::optional<std::string>("initial"));
    ASSERT_TRUE(store.IsCached("k1"));

    EXPECT_THROW(store.Put("k1", "unpersisted"), std::runtime_error);
    EXPECT_EQ(store.Get("k1"), std::optional<std::string>("initial"));

    EXPECT_THROW(store.Put("k2", "unpersisted"), std::runtime_error);
    EXPECT_FALSE(store.IsCached("k2"));
    EXPECT_FALSE(store.Get("k2").has_value());

    EXPECT_THROW(store.Delete("k1"), std::runtime_error);
    EXPECT_TRUE(store.IsCached("k1"));
    EXPECT_EQ(store.Get("k1"), std::optional<std::string>("initial"));
}

}  // namespace
}  // namespace kvstore
