#include "kvstore/kv_store.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <cstddef>
#include <string>
#include <thread>
#include <vector>

namespace kvstore {
namespace {

TEST(KVStoreBasicTest, EmptyStoreInitially) {
    KVStore store;
    EXPECT_EQ(store.Size(), 0U);
    EXPECT_FALSE(store.Get("missing").has_value());
    EXPECT_FALSE(store.Delete("missing"));
}

TEST(KVStoreBasicTest, PutAndGetSingleKey) {
    KVStore store;
    EXPECT_TRUE(store.Put("alpha", "123"));
    EXPECT_EQ(store.Size(), 1U);

    const auto val = store.Get("alpha");
    ASSERT_TRUE(val.has_value());
    EXPECT_EQ(*val, "123");
}

TEST(KVStoreBasicTest, PutOverwritesExistingKeyWithoutChangingSize) {
    KVStore store;
    EXPECT_TRUE(store.Put("user:1", "Alice"));
    EXPECT_FALSE(store.Put("user:1", "Bob"));
    EXPECT_EQ(store.Size(), 1U);

    const auto val = store.Get("user:1");
    ASSERT_TRUE(val.has_value());
    EXPECT_EQ(*val, "Bob");
}

TEST(KVStoreBasicTest, HandlesEmptyKeyAndEmptyValue) {
    KVStore store;
    EXPECT_TRUE(store.Put("empty_value", ""));
    EXPECT_TRUE(store.Put("", "empty_key_value"));
    EXPECT_EQ(store.Size(), 2U);

    const auto emptyVal = store.Get("empty_value");
    ASSERT_TRUE(emptyVal.has_value());
    EXPECT_EQ(*emptyVal, "");

    const auto emptyKeyVal = store.Get("");
    ASSERT_TRUE(emptyKeyVal.has_value());
    EXPECT_EQ(*emptyKeyVal, "empty_key_value");
}

TEST(KVStoreBasicTest, HandlesBinaryDataAndWhitespace) {
    KVStore store;
    const std::string binaryValue("hello\0world\n\t!", 14);
    EXPECT_TRUE(store.Put("bin", binaryValue));

    const auto val = store.Get("bin");
    ASSERT_TRUE(val.has_value());
    EXPECT_EQ(val->size(), binaryValue.size());
    EXPECT_EQ(*val, binaryValue);
}

TEST(KVStoreBasicTest, DeleteRemovesExistingKeyAndUpdatesSize) {
    KVStore store;
    store.Put("k1", "v1");
    store.Put("k2", "v2");
    EXPECT_EQ(store.Size(), 2U);

    EXPECT_TRUE(store.Delete("k1"));
    EXPECT_EQ(store.Size(), 1U);
    EXPECT_FALSE(store.Get("k1").has_value());
    EXPECT_FALSE(store.Delete("k1"));

    const auto remaining = store.Get("k2");
    ASSERT_TRUE(remaining.has_value());
    EXPECT_EQ(*remaining, "v2");
}

TEST(KVStoreBasicTest, MultipleKeysLifecycle) {
    KVStore store;
    constexpr int kCount = 500;
    for (int i = 0; i < kCount; ++i) {
        EXPECT_TRUE(store.Put("key_" + std::to_string(i), "val_" + std::to_string(i)));
    }
    EXPECT_EQ(store.Size(), static_cast<std::size_t>(kCount));

    for (int i = 0; i < kCount; i += 2) {
        EXPECT_TRUE(store.Delete("key_" + std::to_string(i)));
    }
    EXPECT_EQ(store.Size(), static_cast<std::size_t>(kCount / 2));

    for (int i = 0; i < kCount; ++i) {
        const auto val = store.Get("key_" + std::to_string(i));
        if (i % 2 == 0) {
            EXPECT_FALSE(val.has_value());
        } else {
            ASSERT_TRUE(val.has_value());
            EXPECT_EQ(*val, "val_" + std::to_string(i));
        }
    }
}

TEST(KVStoreConcurrencyTest, ConcurrentWritersAndReadersAreThreadSafe) {
    KVStore store;
    constexpr int kWriterThreads = 4;
    constexpr int kReaderThreads = 4;
    constexpr int kKeysPerWriter = 250;

    std::atomic<bool> stopReaders{false};
    std::vector<std::thread> writers;
    std::vector<std::thread> readers;

    for (int w = 0; w < kWriterThreads; ++w) {
        writers.emplace_back([&store, w, kKeysPerWriter]() {
            for (int i = 0; i < kKeysPerWriter; ++i) {
                const std::string key = "w" + std::to_string(w) + "_k" + std::to_string(i);
                store.Put(key, "initial_" + std::to_string(i));
                store.Put(key, "updated_" + std::to_string(i));
                if (i % 5 == 0) {
                    store.Delete(key);
                }
            }
        });
    }

    for (int r = 0; r < kReaderThreads; ++r) {
        readers.emplace_back([&store, &stopReaders, r, kWriterThreads, kKeysPerWriter]() {
            int iter = 0;
            while (!stopReaders.load(std::memory_order_relaxed)) {
                const int w = (r + iter) % kWriterThreads;
                const int k = iter % kKeysPerWriter;
                const std::string key = "w" + std::to_string(w) + "_k" + std::to_string(k);
                (void)store.Get(key);
                (void)store.Size();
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

    std::size_t expectedSize = 0;
    for (int w = 0; w < kWriterThreads; ++w) {
        for (int i = 0; i < kKeysPerWriter; ++i) {
            const std::string key = "w" + std::to_string(w) + "_k" + std::to_string(i);
            const auto val = store.Get(key);
            if (i % 5 == 0) {
                EXPECT_FALSE(val.has_value());
            } else {
                ASSERT_TRUE(val.has_value());
                EXPECT_EQ(*val, "updated_" + std::to_string(i));
                ++expectedSize;
            }
        }
    }
    EXPECT_EQ(store.Size(), expectedSize);
}

}  // namespace
}  // namespace kvstore
