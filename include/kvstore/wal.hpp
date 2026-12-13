#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

namespace kvstore {

inline constexpr std::uint32_t kWalMagic = 0x4C57564BU;  // "KVWL" in little-endian
inline constexpr std::uint8_t kWalVersion = 1U;
inline constexpr std::size_t kWalHeaderSize = 30U;
inline constexpr std::size_t kMaxKeySize = 16U * 1024U * 1024U;    // 16 MiB
inline constexpr std::size_t kMaxValueSize = 64U * 1024U * 1024U;  // 64 MiB

enum class WalOp : std::uint8_t {
    kPut = 1,
    kDelete = 2,
};

struct RecoveryStats {
    std::size_t recordsReplayed = 0;
    std::uint64_t lastSequenceNumber = 0;
    bool truncatedIncompleteTail = false;
    std::uint64_t truncatedBytes = 0;
};

/**
 * @brief Abstract interface for Write-Ahead Log implementations.
 */
class IWriteAheadLog {
public:
    using RecordCallback =
        std::function<void(WalOp op, const std::string& key, const std::string& value)>;

    virtual ~IWriteAheadLog() = default;

    /**
     * @brief Reads and validates records from the start of the WAL, invoking
     *        `onRecord` for each valid record in sequence order.
     */
    virtual RecoveryStats Recover(const RecordCallback& onRecord) = 0;

    /**
     * @brief Appends a PUT record and flushes it to disk before returning.
     * @return Assigned monotonic sequence number.
     */
    virtual std::uint64_t AppendPut(const std::string& key, const std::string& value) = 0;

    /**
     * @brief Appends a DELETE record and flushes it to disk before returning.
     * @return Assigned monotonic sequence number.
     */
    virtual std::uint64_t AppendDelete(const std::string& key) = 0;

    virtual std::uint64_t LastSequenceNumber() const = 0;
    virtual std::uint64_t FileSizeBytes() const = 0;
};

/**
 * @brief Binary Write-Ahead Log with explicit little-endian framing,
 *        sequence numbers, dual CRC32 checksums, and OS-level disk flush.
 *
 * Binary Record Format (little-endian):
 *   [0..4)    uint32_t magic          (0x4C57564B = "KVWL")
 *   [4..5)    uint8_t  version        (1)
 *   [5..6)    uint8_t  op_type        (1 = PUT, 2 = DELETE)
 *   [6..14)   uint64_t seq_num        (monotonic starting at 1)
 *   [14..18)  uint32_t key_len        (byte length of key)
 *   [18..22)  uint32_t val_len        (byte length of value; 0 for DELETE)
 *   [22..26)  uint32_t header_crc32   (CRC32 over bytes [0..22))
 *   [26..30)  uint32_t payload_crc32  (CRC32 over key bytes + value bytes)
 *   [30..30+k)         key bytes
 *   [30+k..30+k+v)     value bytes
 *
 * Thread Safety:
 * - All public methods acquire `mutex_` internally.
 */
class BinaryWriteAheadLog final : public IWriteAheadLog {
public:
    explicit BinaryWriteAheadLog(std::filesystem::path walPath);
    ~BinaryWriteAheadLog() override;

    BinaryWriteAheadLog(const BinaryWriteAheadLog&) = delete;
    BinaryWriteAheadLog& operator=(const BinaryWriteAheadLog&) = delete;
    BinaryWriteAheadLog(BinaryWriteAheadLog&&) = delete;
    BinaryWriteAheadLog& operator=(BinaryWriteAheadLog&&) = delete;

    RecoveryStats Recover(const RecordCallback& onRecord) override;
    std::uint64_t AppendPut(const std::string& key, const std::string& value) override;
    std::uint64_t AppendDelete(const std::string& key) override;

    std::uint64_t LastSequenceNumber() const override;
    std::uint64_t FileSizeBytes() const override;

    const std::filesystem::path& Path() const noexcept { return walPath_; }

    static std::uint32_t ComputeCrc32(const std::uint8_t* data, std::size_t length) noexcept;

private:
    class NativeFile;

    std::uint64_t AppendRecord(WalOp op, const std::string& key, const std::string& value);
    static void ValidateLengths(WalOp op, std::size_t keyLen, std::size_t valLen);

    std::filesystem::path walPath_;
    mutable std::mutex mutex_;
    std::unique_ptr<NativeFile> file_;
    std::uint64_t lastSeq_ = 0;
    bool recovered_ = false;
};

}  // namespace kvstore
