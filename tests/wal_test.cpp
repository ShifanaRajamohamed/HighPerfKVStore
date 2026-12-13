#include "kvstore/kv_store.hpp"
#include "kvstore/wal.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace kvstore {
namespace {

class TempWalDir {
public:
    explicit TempWalDir(const std::string& name) {
        static std::atomic<std::uint64_t> counter{0};
        const auto id = counter.fetch_add(1, std::memory_order_relaxed);
        dir_ = std::filesystem::temp_directory_path() /
               ("highperf_kv_wal_test_" + name + "_" + std::to_string(id));
        std::filesystem::remove_all(dir_);
        std::filesystem::create_directories(dir_);
    }

    ~TempWalDir() {
        std::error_code ec;
        std::filesystem::remove_all(dir_, ec);
    }

    std::filesystem::path File(const std::string& filename) const { return dir_ / filename; }
    const std::filesystem::path& Path() const { return dir_; }

private:
    std::filesystem::path dir_;
};

std::vector<std::uint8_t> ReadFileBytes(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in.is_open()) {
        throw std::runtime_error("Failed to open file for reading in test");
    }
    const auto size = static_cast<std::size_t>(in.tellg());
    in.seekg(0, std::ios::beg);
    std::vector<std::uint8_t> buf(size);
    if (size > 0 && !in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(size))) {
        throw std::runtime_error("Failed to read file bytes in test");
    }
    return buf;
}

void WriteFileBytes(const std::filesystem::path& path, const std::vector<std::uint8_t>& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        throw std::runtime_error("Failed to open file for writing in test");
    }
    if (!bytes.empty()) {
        out.write(reinterpret_cast<const char*>(bytes.data()),
                  static_cast<std::streamsize>(bytes.size()));
    }
    out.flush();
    if (!out) {
        throw std::runtime_error("Failed to write bytes in test");
    }
}

void WriteU32LE(std::vector<std::uint8_t>& buf, std::size_t offset, std::uint32_t value) {
    buf[offset] = static_cast<std::uint8_t>(value & 0xFFU);
    buf[offset + 1] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
    buf[offset + 2] = static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
    buf[offset + 3] = static_cast<std::uint8_t>((value >> 24U) & 0xFFU);
}

void WriteU64LE(std::vector<std::uint8_t>& buf, std::size_t offset, std::uint64_t value) {
    for (std::size_t i = 0; i < 8; ++i) {
        buf[offset + i] = static_cast<std::uint8_t>((value >> (i * 8U)) & 0xFFU);
    }
}

class FailingWal final : public IWriteAheadLog {
public:
    RecoveryStats Recover(const RecordCallback& onRecord) override {
        if (onRecord) {
            onRecord(WalOp::kPut, "preexisting", "initial");
        }
        RecoveryStats stats{};
        stats.recordsReplayed = 1;
        stats.lastSequenceNumber = 1;
        lastSeq_ = 1;
        return stats;
    }

    std::uint64_t AppendPut(const std::string&, const std::string&) override {
        if (failWrites_) {
            throw std::runtime_error("Simulated WAL write failure on PUT");
        }
        return ++lastSeq_;
    }

    std::uint64_t AppendDelete(const std::string&) override {
        if (failWrites_) {
            throw std::runtime_error("Simulated WAL write failure on DELETE");
        }
        return ++lastSeq_;
    }

    std::uint64_t LastSequenceNumber() const override { return lastSeq_; }
    std::uint64_t FileSizeBytes() const override { return 0; }

    void SetFailWrites(bool fail) { failWrites_ = fail; }

private:
    std::uint64_t lastSeq_ = 0;
    bool failWrites_ = true;
};

TEST(KVStoreWalTest, MissingWalFileInitializesEmptyStoreAndPersists) {
    TempWalDir tmp("missing_wal");
    const auto walPath = tmp.File("nested/dir/store.wal");
    ASSERT_FALSE(std::filesystem::exists(walPath));

    {
        KVStore store(walPath);
        EXPECT_TRUE(store.HasWal());
        EXPECT_EQ(store.Size(), 0U);
        EXPECT_EQ(store.LastRecoveryStats().recordsReplayed, 0U);
        EXPECT_FALSE(store.Get("missing").has_value());
    }

    EXPECT_TRUE(std::filesystem::exists(walPath));
}

TEST(KVStoreWalTest, PutAndGetPersistAcrossRestart) {
    TempWalDir tmp("put_restart");
    const auto walPath = tmp.File("kv.wal");

    {
        KVStore store(walPath);
        EXPECT_TRUE(store.Put("user:1", "Alice"));
        EXPECT_TRUE(store.Put("user:2", "Bob"));
        EXPECT_EQ(store.Size(), 2U);
    }

    {
        KVStore recovered(walPath);
        EXPECT_EQ(recovered.LastRecoveryStats().recordsReplayed, 2U);
        EXPECT_EQ(recovered.LastRecoveryStats().lastSequenceNumber, 2U);
        EXPECT_EQ(recovered.Size(), 2U);

        const auto v1 = recovered.Get("user:1");
        const auto v2 = recovered.Get("user:2");
        ASSERT_TRUE(v1.has_value());
        ASSERT_TRUE(v2.has_value());
        EXPECT_EQ(*v1, "Alice");
        EXPECT_EQ(*v2, "Bob");
        EXPECT_FALSE(recovered.Get("user:3").has_value());
    }
}

TEST(KVStoreWalTest, DeletePersistsAcrossRecovery) {
    TempWalDir tmp("delete_restart");
    const auto walPath = tmp.File("kv.wal");

    {
        KVStore store(walPath);
        store.Put("k1", "v1");
        store.Put("k2", "v2");
        EXPECT_TRUE(store.Delete("k1"));
        EXPECT_FALSE(store.Delete("nonexistent"));
        EXPECT_EQ(store.Size(), 1U);
    }

    {
        KVStore recovered(walPath);
        EXPECT_EQ(recovered.LastRecoveryStats().recordsReplayed, 3U);
        EXPECT_EQ(recovered.Size(), 1U);
        EXPECT_FALSE(recovered.Get("k1").has_value());

        const auto v2 = recovered.Get("k2");
        ASSERT_TRUE(v2.has_value());
        EXPECT_EQ(*v2, "v2");
    }
}

TEST(KVStoreWalTest, MultipleOperationsAndSequenceContinuityAcrossRestarts) {
    TempWalDir tmp("multi_restart");
    const auto walPath = tmp.File("kv.wal");

    {
        KVStore store(walPath);
        store.Put("a", "1");
        store.Put("b", "2");
        store.Put("a", "1_updated");
        store.Delete("b");
        store.Put("c", "3");
    }

    {
        KVStore store(walPath);
        EXPECT_EQ(store.LastRecoveryStats().recordsReplayed, 5U);
        EXPECT_EQ(store.LastRecoveryStats().lastSequenceNumber, 5U);
        EXPECT_EQ(store.Size(), 2U);
        EXPECT_EQ(store.Get("a"), std::optional<std::string>("1_updated"));
        EXPECT_FALSE(store.Get("b").has_value());
        EXPECT_EQ(store.Get("c"), std::optional<std::string>("3"));

        // Continue mutating after recovery to verify sequence numbers keep advancing cleanly.
        store.Put("b", "2_reborn");
        store.Delete("a");
    }

    {
        KVStore store(walPath);
        EXPECT_EQ(store.LastRecoveryStats().recordsReplayed, 7U);
        EXPECT_EQ(store.LastRecoveryStats().lastSequenceNumber, 7U);
        EXPECT_EQ(store.Size(), 2U);
        EXPECT_FALSE(store.Get("a").has_value());
        EXPECT_EQ(store.Get("b"), std::optional<std::string>("2_reborn"));
        EXPECT_EQ(store.Get("c"), std::optional<std::string>("3"));
    }
}

TEST(KVStoreWalTest, EmptyKeysValuesAndBinaryPayloadsRecoverCorrectly) {
    TempWalDir tmp("empty_binary");
    const auto walPath = tmp.File("kv.wal");
    const std::string binaryVal("bin\0data\n\r\t!", 12);

    {
        KVStore store(walPath);
        EXPECT_TRUE(store.Put("", "empty_key_val"));
        EXPECT_TRUE(store.Put("empty_val", ""));
        EXPECT_TRUE(store.Put("bin", binaryVal));
        EXPECT_TRUE(store.Put("to_delete", ""));
        EXPECT_TRUE(store.Delete("to_delete"));
    }

    {
        KVStore recovered(walPath);
        EXPECT_EQ(recovered.Size(), 3U);
        EXPECT_EQ(recovered.Get(""), std::optional<std::string>("empty_key_val"));
        EXPECT_EQ(recovered.Get("empty_val"), std::optional<std::string>(""));

        const auto bin = recovered.Get("bin");
        ASSERT_TRUE(bin.has_value());
        EXPECT_EQ(bin->size(), binaryVal.size());
        EXPECT_EQ(*bin, binaryVal);
        EXPECT_FALSE(recovered.Get("to_delete").has_value());
    }
}

TEST(KVStoreWalTest, IncompleteTrailingPayloadIsSafelyTruncated) {
    TempWalDir tmp("incomplete_payload");
    const auto walPath = tmp.File("kv.wal");

    {
        KVStore store(walPath);
        store.Put("k1", "value_one");
        store.Put("k2", "value_two_longer_payload");
    }

    auto bytes = ReadFileBytes(walPath);
    ASSERT_GT(bytes.size(), 10U);
    // Chop off the final 8 bytes of record #2's payload to simulate a crash mid-write.
    bytes.resize(bytes.size() - 8U);
    WriteFileBytes(walPath, bytes);

    {
        KVStore recovered(walPath);
        const auto& stats = recovered.LastRecoveryStats();
        EXPECT_EQ(stats.recordsReplayed, 1U);
        EXPECT_EQ(stats.lastSequenceNumber, 1U);
        EXPECT_TRUE(stats.truncatedIncompleteTail);
        EXPECT_GT(stats.truncatedBytes, 0U);

        EXPECT_EQ(recovered.Size(), 1U);
        EXPECT_EQ(recovered.Get("k1"), std::optional<std::string>("value_one"));
        EXPECT_FALSE(recovered.Get("k2").has_value());

        // Appending after tail truncation must remain valid across another restart.
        recovered.Put("k3", "after_truncation");
    }

    {
        KVStore reopened(walPath);
        EXPECT_EQ(reopened.LastRecoveryStats().recordsReplayed, 2U);
        EXPECT_FALSE(reopened.LastRecoveryStats().truncatedIncompleteTail);
        EXPECT_EQ(reopened.Get("k1"), std::optional<std::string>("value_one"));
        EXPECT_EQ(reopened.Get("k3"), std::optional<std::string>("after_truncation"));
    }
}

TEST(KVStoreWalTest, IncompleteTrailingHeaderIsSafelyTruncated) {
    TempWalDir tmp("incomplete_header");
    const auto walPath = tmp.File("kv.wal");

    {
        KVStore store(walPath);
        store.Put("first", "ok");
    }

    const std::size_t firstRecordSize = ReadFileBytes(walPath).size();

    {
        KVStore store(walPath);
        store.Put("second", "will_be_cut_in_header");
    }

    auto bytes = ReadFileBytes(walPath);
    ASSERT_GT(bytes.size(), firstRecordSize + 10U);
    // Leave only the first 10 bytes of the 30-byte header for record #2.
    bytes.resize(firstRecordSize + 10U);
    WriteFileBytes(walPath, bytes);

    {
        KVStore recovered(walPath);
        const auto& stats = recovered.LastRecoveryStats();
        EXPECT_EQ(stats.recordsReplayed, 1U);
        EXPECT_TRUE(stats.truncatedIncompleteTail);
        EXPECT_EQ(stats.truncatedBytes, 10U);
        EXPECT_EQ(recovered.Size(), 1U);
        EXPECT_EQ(recovered.Get("first"), std::optional<std::string>("ok"));
        EXPECT_FALSE(recovered.Get("second").has_value());
    }
}

TEST(KVStoreWalTest, IncompleteTrailingHeaderWithValidSequenceIsSafelyTruncated) {
    TempWalDir tmp("incomplete_header_valid_seq");
    const auto walPath = tmp.File("kv.wal");

    {
        KVStore store(walPath);
        store.Put("first", "ok");
    }

    const std::size_t firstRecordSize = ReadFileBytes(walPath).size();

    {
        KVStore store(walPath);
        store.Put("second", "will_be_cut_after_seq");
    }

    auto bytes = ReadFileBytes(walPath);
    ASSERT_GT(bytes.size(), firstRecordSize + 18U);
    // Keep 18 bytes of record #2's 30-byte header so magic, version, op, and seq_num (2) are intact.
    bytes.resize(firstRecordSize + 18U);
    WriteFileBytes(walPath, bytes);

    {
        KVStore recovered(walPath);
        const auto& stats = recovered.LastRecoveryStats();
        EXPECT_EQ(stats.recordsReplayed, 1U);
        EXPECT_TRUE(stats.truncatedIncompleteTail);
        EXPECT_EQ(stats.truncatedBytes, 18U);
        EXPECT_EQ(recovered.Size(), 1U);
        EXPECT_EQ(recovered.Get("first"), std::optional<std::string>("ok"));
        EXPECT_FALSE(recovered.Get("second").has_value());
    }
}

TEST(KVStoreWalTest, PartialHeaderWithInvalidSequenceIsRejected) {
    TempWalDir tmp("partial_header_bad_seq");
    const auto walPath = tmp.File("kv.wal");

    {
        KVStore store(walPath);
        store.Put("first", "ok");
    }

    const std::size_t firstRecordSize = ReadFileBytes(walPath).size();

    {
        KVStore store(walPath);
        store.Put("second", "cut_after_corrupted_seq");
    }

    auto bytes = ReadFileBytes(walPath);
    ASSERT_GT(bytes.size(), firstRecordSize + 18U);
    bytes.resize(firstRecordSize + 18U);
    // Corrupt seq_num (bytes [6..14) of record #2) from 2 to 99.
    WriteU64LE(bytes, firstRecordSize + 6U, 99ULL);
    WriteFileBytes(walPath, bytes);

    EXPECT_THROW({ KVStore recovered(walPath); }, std::runtime_error);
}

TEST(KVStoreWalTest, ZeroSequenceNumberIsRejected) {
    TempWalDir tmp("zero_seq");
    const auto walPath = tmp.File("kv.wal");

    {
        KVStore store(walPath);
        store.Put("k1", "v1");
    }

    auto bytes = ReadFileBytes(walPath);
    ASSERT_GE(bytes.size(), kWalHeaderSize);
    WriteU64LE(bytes, 6U, 0ULL);
    const std::uint32_t newHeaderCrc = BinaryWriteAheadLog::ComputeCrc32(bytes.data(), 22U);
    WriteU32LE(bytes, 22U, newHeaderCrc);
    WriteFileBytes(walPath, bytes);

    EXPECT_THROW({ KVStore recovered(walPath); }, std::runtime_error);
}

TEST(KVStoreWalTest, CorruptedPayloadChecksumIsRejected) {
    TempWalDir tmp("corrupt_payload");
    const auto walPath = tmp.File("kv.wal");

    {
        KVStore store(walPath);
        store.Put("secret", "original_value");
    }

    auto bytes = ReadFileBytes(walPath);
    ASSERT_FALSE(bytes.empty());
    // Flip a bit in the last byte of the payload.
    bytes.back() ^= 0xFFU;
    WriteFileBytes(walPath, bytes);

    EXPECT_THROW({ KVStore recovered(walPath); }, std::runtime_error);
}

TEST(KVStoreWalTest, CorruptedHeaderOrMagicIsRejected) {
    TempWalDir tmp("corrupt_header");
    const auto walPath = tmp.File("kv.wal");

    {
        KVStore store(walPath);
        store.Put("k", "v");
    }

    auto bytes = ReadFileBytes(walPath);
    ASSERT_GE(bytes.size(), kWalHeaderSize);
    bytes[0] ^= 0x01U;  // Corrupt magic byte -> header CRC and magic fail
    WriteFileBytes(walPath, bytes);

    EXPECT_THROW({ KVStore recovered(walPath); }, std::runtime_error);
}

TEST(KVStoreWalTest, OutOfOrderSequenceNumberIsRejected) {
    TempWalDir tmp("bad_seq");
    const auto walPath = tmp.File("kv.wal");

    {
        KVStore store(walPath);
        store.Put("k1", "v1");
        store.Put("k2", "v2");
    }

    auto bytes = ReadFileBytes(walPath);
    // Record 1 size = 30 + 2 + 2 = 34 bytes. Record 2 starts at offset 34.
    const std::size_t rec2Offset = kWalHeaderSize + 4U;
    ASSERT_GE(bytes.size(), rec2Offset + kWalHeaderSize);

    // Rewrite record 2's seq_num to 99 and recompute its header CRC so only seq validation triggers.
    WriteU64LE(bytes, rec2Offset + 6U, 99ULL);
    const std::uint32_t newHeaderCrc =
        BinaryWriteAheadLog::ComputeCrc32(bytes.data() + rec2Offset, 22U);
    WriteU32LE(bytes, rec2Offset + 22U, newHeaderCrc);
    WriteFileBytes(walPath, bytes);

    EXPECT_THROW({ KVStore recovered(walPath); }, std::runtime_error);
}

TEST(KVStoreWalTest, GarbagePrefixShorterThanHeaderIsRejected) {
    TempWalDir tmp("short_garbage");
    const auto walPath = tmp.File("kv.wal");
    WriteFileBytes(walPath, {'B', 'A', 'D'});

    EXPECT_THROW({ KVStore recovered(walPath); }, std::runtime_error);
}

TEST(KVStoreWalTest, DirectoryPathFailsToOpenWal) {
    TempWalDir tmp("dir_as_wal");
    EXPECT_THROW({ KVStore store(tmp.Path()); }, std::runtime_error);
}

TEST(KVStoreWalTest, WriteFailurePreservesConsistentInMemoryState) {
    auto failingWal = std::make_unique<FailingWal>();
    FailingWal* walPtr = failingWal.get();
    KVStore store(std::move(failingWal));

    ASSERT_EQ(store.Size(), 1U);
    ASSERT_EQ(store.Get("preexisting"), std::optional<std::string>("initial"));

    // Failed PUT must throw and must NOT insert or overwrite in-memory data.
    EXPECT_THROW(store.Put("new_key", "new_val"), std::runtime_error);
    EXPECT_EQ(store.Size(), 1U);
    EXPECT_FALSE(store.Get("new_key").has_value());

    EXPECT_THROW(store.Put("preexisting", "mutated"), std::runtime_error);
    EXPECT_EQ(store.Get("preexisting"), std::optional<std::string>("initial"));

    // Failed DELETE must throw and must NOT erase the key from memory.
    EXPECT_THROW(store.Delete("preexisting"), std::runtime_error);
    EXPECT_EQ(store.Size(), 1U);
    EXPECT_EQ(store.Get("preexisting"), std::optional<std::string>("initial"));

    // Once WAL recovers write capability, operations succeed normally.
    walPtr->SetFailWrites(false);
    EXPECT_TRUE(store.Put("new_key", "persisted"));
    EXPECT_EQ(store.Size(), 2U);
    EXPECT_TRUE(store.Delete("preexisting"));
    EXPECT_EQ(store.Size(), 1U);
}

TEST(KVStoreWalTest, ConcurrentWalWritesRecoverConsistently) {
    TempWalDir tmp("concurrent_wal");
    const auto walPath = tmp.File("concurrent.wal");

    constexpr int kWriters = 4;
    constexpr int kOpsPerWriter = 40;

    {
        KVStore store(walPath);
        std::vector<std::thread> threads;
        for (int w = 0; w < kWriters; ++w) {
            threads.emplace_back([&store, w, kOpsPerWriter]() {
                for (int i = 0; i < kOpsPerWriter; ++i) {
                    const std::string key = "t" + std::to_string(w) + "_k" + std::to_string(i);
                    store.Put(key, "v1");
                    store.Put(key, "v2");
                    if (i % 4 == 0) {
                        store.Delete(key);
                    }
                }
            });
        }
        for (auto& t : threads) {
            t.join();
        }
    }

    KVStore recovered(walPath);
    std::size_t expectedSize = 0;
    for (int w = 0; w < kWriters; ++w) {
        for (int i = 0; i < kOpsPerWriter; ++i) {
            const std::string key = "t" + std::to_string(w) + "_k" + std::to_string(i);
            const auto val = recovered.Get(key);
            if (i % 4 == 0) {
                EXPECT_FALSE(val.has_value());
            } else {
                ASSERT_TRUE(val.has_value());
                EXPECT_EQ(*val, "v2");
                ++expectedSize;
            }
        }
    }
    EXPECT_EQ(recovered.Size(), expectedSize);
}

}  // namespace
}  // namespace kvstore
