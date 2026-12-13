#include "kvstore/wal.hpp"

#include <array>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace kvstore {
namespace {

constexpr std::array<std::uint32_t, 256> BuildCrc32Table() noexcept {
    std::array<std::uint32_t, 256> table{};
    for (std::uint32_t i = 0; i < 256; ++i) {
        std::uint32_t crc = i;
        for (int bit = 0; bit < 8; ++bit) {
            if ((crc & 1U) != 0U) {
                crc = (crc >> 1U) ^ 0xEDB88320U;
            } else {
                crc >>= 1U;
            }
        }
        table[i] = crc;
    }
    return table;
}

constexpr auto kCrc32Table = BuildCrc32Table();

std::uint32_t UpdateCrc32(std::uint32_t crc, const std::uint8_t* data, std::size_t length) noexcept {
    crc = ~crc;
    for (std::size_t i = 0; i < length; ++i) {
        const std::uint8_t index = static_cast<std::uint8_t>((crc ^ data[i]) & 0xFFU);
        crc = (crc >> 8U) ^ kCrc32Table[index];
    }
    return ~crc;
}

void AppendU8(std::vector<std::uint8_t>& out, std::uint8_t value) {
    out.push_back(value);
}

void AppendU32LE(std::vector<std::uint8_t>& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>(value & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((value >> 24U) & 0xFFU));
}

void AppendU64LE(std::vector<std::uint8_t>& out, std::uint64_t value) {
    for (int shift = 0; shift < 64; shift += 8) {
        out.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFU));
    }
}

std::uint32_t ReadU32LE(const std::uint8_t* ptr) noexcept {
    return static_cast<std::uint32_t>(ptr[0]) |
           (static_cast<std::uint32_t>(ptr[1]) << 8U) |
           (static_cast<std::uint32_t>(ptr[2]) << 16U) |
           (static_cast<std::uint32_t>(ptr[3]) << 24U);
}

std::uint64_t ReadU64LE(const std::uint8_t* ptr) noexcept {
    std::uint64_t value = 0;
    for (int i = 0; i < 8; ++i) {
        value |= (static_cast<std::uint64_t>(ptr[i]) << (i * 8));
    }
    return value;
}

bool IsValidPartialHeaderPrefix(const std::uint8_t* buf, std::size_t len,
                                std::uint64_t expectedSeq) noexcept {
    std::array<std::uint8_t, 4> expectedMagic{};
    expectedMagic[0] = static_cast<std::uint8_t>(kWalMagic & 0xFFU);
    expectedMagic[1] = static_cast<std::uint8_t>((kWalMagic >> 8U) & 0xFFU);
    expectedMagic[2] = static_cast<std::uint8_t>((kWalMagic >> 16U) & 0xFFU);
    expectedMagic[3] = static_cast<std::uint8_t>((kWalMagic >> 24U) & 0xFFU);

    const std::size_t magicBytes = len < 4U ? len : 4U;
    for (std::size_t i = 0; i < magicBytes; ++i) {
        if (buf[i] != expectedMagic[i]) {
            return false;
        }
    }
    if (len >= 5U && buf[4] != kWalVersion) {
        return false;
    }
    if (len >= 6U && buf[5] != static_cast<std::uint8_t>(WalOp::kPut) &&
        buf[5] != static_cast<std::uint8_t>(WalOp::kDelete)) {
        return false;
    }
    if (len >= 14U && ReadU64LE(buf + 6) != expectedSeq) {
        return false;
    }
    return true;
}

#ifdef _WIN32
std::string FormatWin32Error(DWORD err) {
    char* msgBuf = nullptr;
    const DWORD len = ::FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, err, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        reinterpret_cast<LPSTR>(&msgBuf), 0, nullptr);
    std::string result = (len > 0 && msgBuf != nullptr)
                             ? std::string(msgBuf, len)
                             : ("Windows error code " + std::to_string(err));
    if (msgBuf != nullptr) {
        ::LocalFree(msgBuf);
    }
    while (!result.empty() && (result.back() == '\r' || result.back() == '\n')) {
        result.pop_back();
    }
    return result;
}
#else
class PosixFd {
public:
    explicit PosixFd(int fd = -1) noexcept : fd_(fd) {}
    ~PosixFd() { Reset(); }

    PosixFd(const PosixFd&) = delete;
    PosixFd& operator=(const PosixFd&) = delete;

    PosixFd(PosixFd&& other) noexcept : fd_(other.fd_) { other.fd_ = -1; }
    PosixFd& operator=(PosixFd&& other) noexcept {
        if (this != &other) {
            Reset();
            fd_ = other.fd_;
            other.fd_ = -1;
        }
        return *this;
    }

    int Get() const noexcept { return fd_; }
    bool IsValid() const noexcept { return fd_ >= 0; }

    void Reset(int newFd = -1) noexcept {
        if (fd_ >= 0) {
            ::close(fd_);
        }
        fd_ = newFd;
    }

private:
    int fd_ = -1;
};

void SyncParentDirectory(const std::filesystem::path& filePath) {
    std::filesystem::path dirPath = filePath.parent_path();
    if (dirPath.empty()) {
        dirPath = ".";
    }

#ifdef O_DIRECTORY
    constexpr int kDirOpenFlags = O_RDONLY | O_DIRECTORY;
#else
    constexpr int kDirOpenFlags = O_RDONLY;
#endif
    PosixFd dirFd(::open(dirPath.c_str(), kDirOpenFlags));
    if (!dirFd.IsValid()) {
        const int err = errno;
        throw std::runtime_error("Failed to open WAL parent directory '" + dirPath.string() +
                                 "': " + std::strerror(err));
    }

    while (::fsync(dirFd.Get()) != 0) {
        if (errno == EINTR) {
            continue;
        }
        const int err = errno;
        throw std::runtime_error("Failed to sync WAL parent directory '" + dirPath.string() +
                                 "': " + std::strerror(err));
    }
}
#endif

}  // namespace

class BinaryWriteAheadLog::NativeFile {
public:
    explicit NativeFile(const std::filesystem::path& path) {
#ifdef _WIN32
        handle_ = ::CreateFileW(
            path.c_str(),
            GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ,
            nullptr,
            OPEN_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
        if (handle_ == INVALID_HANDLE_VALUE) {
            const DWORD err = ::GetLastError();
            throw std::runtime_error("Failed to open WAL file '" + path.string() +
                                     "': " + FormatWin32Error(err));
        }
#else
        bool createdNewFile = false;
        fd_.Reset(::open(path.c_str(), O_RDWR | O_CREAT | O_EXCL, 0644));
        if (fd_.IsValid()) {
            createdNewFile = true;
        } else {
            const int openErr = errno;
            if (openErr != EEXIST) {
                throw std::runtime_error("Failed to open WAL file '" + path.string() +
                                         "': " + std::strerror(openErr));
            }
            fd_.Reset(::open(path.c_str(), O_RDWR, 0644));
            if (!fd_.IsValid()) {
                const int reopenErr = errno;
                if (reopenErr != ENOENT) {
                    throw std::runtime_error("Failed to open WAL file '" + path.string() +
                                             "': " + std::strerror(reopenErr));
                }
                fd_.Reset(::open(path.c_str(), O_RDWR | O_CREAT | O_EXCL, 0644));
                if (fd_.IsValid()) {
                    createdNewFile = true;
                } else {
                    const int retryErr = errno;
                    throw std::runtime_error("Failed to open WAL file '" + path.string() +
                                             "': " + std::strerror(retryErr));
                }
            }
        }

        if (createdNewFile) {
            Sync();
            SyncParentDirectory(path);
        }
#endif
    }

    ~NativeFile() {
#ifdef _WIN32
        if (handle_ != INVALID_HANDLE_VALUE) {
            ::CloseHandle(handle_);
            handle_ = INVALID_HANDLE_VALUE;
        }
#endif
    }

    NativeFile(const NativeFile&) = delete;
    NativeFile& operator=(const NativeFile&) = delete;

    std::uint64_t Size() const {
#ifdef _WIN32
        LARGE_INTEGER size{};
        if (!::GetFileSizeEx(handle_, &size)) {
            throw std::runtime_error("Failed to query WAL file size: " +
                                     FormatWin32Error(::GetLastError()));
        }
        return static_cast<std::uint64_t>(size.QuadPart);
#else
        struct stat st{};
        if (::fstat(fd_.Get(), &st) != 0) {
            throw std::runtime_error(std::string("Failed to query WAL file size: ") +
                                     std::strerror(errno));
        }
        return static_cast<std::uint64_t>(st.st_size);
#endif
    }

    void Seek(std::uint64_t offset) {
#ifdef _WIN32
        LARGE_INTEGER pos{};
        pos.QuadPart = static_cast<LONGLONG>(offset);
        if (!::SetFilePointerEx(handle_, pos, nullptr, FILE_BEGIN)) {
            throw std::runtime_error("Failed to seek WAL file: " +
                                     FormatWin32Error(::GetLastError()));
        }
#else
        if (::lseek(fd_.Get(), static_cast<off_t>(offset), SEEK_SET) < 0) {
            throw std::runtime_error(std::string("Failed to seek WAL file: ") +
                                     std::strerror(errno));
        }
#endif
    }

    std::size_t ReadUpTo(std::uint8_t* buffer, std::size_t count) {
        std::size_t totalRead = 0;
        while (totalRead < count) {
#ifdef _WIN32
            const std::size_t remaining = count - totalRead;
            const DWORD chunk = static_cast<DWORD>(
                remaining > static_cast<std::size_t>(std::numeric_limits<DWORD>::max())
                    ? std::numeric_limits<DWORD>::max()
                    : remaining);
            DWORD bytesRead = 0;
            if (!::ReadFile(handle_, buffer + totalRead, chunk, &bytesRead, nullptr)) {
                throw std::runtime_error("Failed to read WAL file: " +
                                         FormatWin32Error(::GetLastError()));
            }
            if (bytesRead == 0) {
                break;
            }
            totalRead += static_cast<std::size_t>(bytesRead);
#else
            const ssize_t bytesRead = ::read(fd_.Get(), buffer + totalRead, count - totalRead);
            if (bytesRead < 0) {
                if (errno == EINTR) {
                    continue;
                }
                throw std::runtime_error(std::string("Failed to read WAL file: ") +
                                         std::strerror(errno));
            }
            if (bytesRead == 0) {
                break;
            }
            totalRead += static_cast<std::size_t>(bytesRead);
#endif
        }
        return totalRead;
    }

    void ReadExact(std::uint8_t* buffer, std::size_t count) {
        const std::size_t bytesRead = ReadUpTo(buffer, count);
        if (bytesRead != count) {
            throw std::runtime_error("Unexpected EOF while reading WAL record payload");
        }
    }

    void WriteAll(const std::uint8_t* buffer, std::size_t count) {
        std::size_t totalWritten = 0;
        while (totalWritten < count) {
#ifdef _WIN32
            const std::size_t remaining = count - totalWritten;
            const DWORD chunk = static_cast<DWORD>(
                remaining > static_cast<std::size_t>(std::numeric_limits<DWORD>::max())
                    ? std::numeric_limits<DWORD>::max()
                    : remaining);
            DWORD bytesWritten = 0;
            if (!::WriteFile(handle_, buffer + totalWritten, chunk, &bytesWritten, nullptr) ||
                bytesWritten == 0) {
                throw std::runtime_error("Failed to write WAL record: " +
                                         FormatWin32Error(::GetLastError()));
            }
            totalWritten += static_cast<std::size_t>(bytesWritten);
#else
            const ssize_t bytesWritten = ::write(fd_.Get(), buffer + totalWritten, count - totalWritten);
            if (bytesWritten < 0) {
                if (errno == EINTR) {
                    continue;
                }
                throw std::runtime_error(std::string("Failed to write WAL record: ") +
                                         std::strerror(errno));
            }
            if (bytesWritten == 0) {
                throw std::runtime_error("Failed to write WAL record: 0 bytes written");
            }
            totalWritten += static_cast<std::size_t>(bytesWritten);
#endif
        }
    }

    void Sync() {
#ifdef _WIN32
        if (!::FlushFileBuffers(handle_)) {
            throw std::runtime_error("Failed to flush WAL to disk: " +
                                     FormatWin32Error(::GetLastError()));
        }
#else
        while (::fsync(fd_.Get()) != 0) {
            if (errno == EINTR) {
                continue;
            }
            throw std::runtime_error(std::string("Failed to sync WAL to disk: ") +
                                     std::strerror(errno));
        }
#endif
    }

    void Truncate(std::uint64_t newSize) {
        Seek(newSize);
#ifdef _WIN32
        if (!::SetEndOfFile(handle_)) {
            throw std::runtime_error("Failed to truncate WAL file: " +
                                     FormatWin32Error(::GetLastError()));
        }
#else
        while (::ftruncate(fd_.Get(), static_cast<off_t>(newSize)) != 0) {
            if (errno == EINTR) {
                continue;
            }
            throw std::runtime_error(std::string("Failed to truncate WAL file: ") +
                                     std::strerror(errno));
        }
#endif
    }

    bool TryTruncate(std::uint64_t newSize) noexcept {
        try {
            Truncate(newSize);
            return true;
        } catch (...) {
            return false;
        }
    }

private:
#ifdef _WIN32
    HANDLE handle_ = INVALID_HANDLE_VALUE;
#else
    PosixFd fd_;
#endif
};

BinaryWriteAheadLog::BinaryWriteAheadLog(std::filesystem::path walPath)
    : walPath_(std::move(walPath)) {
    if (walPath_.empty()) {
        throw std::invalid_argument("WAL path must not be empty");
    }

    std::error_code ec;
    const auto parent = walPath_.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            throw std::runtime_error("Failed to create WAL directory '" + parent.string() +
                                     "': " + ec.message());
        }
    }

    if (std::filesystem::is_directory(walPath_, ec)) {
        throw std::runtime_error("WAL path refers to a directory: " + walPath_.string());
    }

    file_ = std::make_unique<NativeFile>(walPath_);
    if (file_->Size() == 0U) {
        recovered_ = true;
    }
}

BinaryWriteAheadLog::~BinaryWriteAheadLog() = default;

std::uint32_t BinaryWriteAheadLog::ComputeCrc32(const std::uint8_t* data,
                                                std::size_t length) noexcept {
    return UpdateCrc32(0U, data, length);
}

void BinaryWriteAheadLog::ValidateLengths(WalOp op, std::size_t keyLen, std::size_t valLen) {
    if (keyLen > kMaxKeySize) {
        throw std::invalid_argument("Key size exceeds maximum WAL key limit");
    }
    if (valLen > kMaxValueSize) {
        throw std::invalid_argument("Value size exceeds maximum WAL value limit");
    }
    if (op == WalOp::kDelete && valLen != 0U) {
        throw std::invalid_argument("DELETE WAL record must have an empty value");
    }
}

RecoveryStats BinaryWriteAheadLog::Recover(const RecordCallback& onRecord) {
    std::lock_guard<std::mutex> lock(mutex_);

    RecoveryStats stats{};
    const std::uint64_t fileSize = file_->Size();
    file_->Seek(0U);

    std::uint64_t offset = 0;
    std::uint64_t expectedSeq = 1;
    bool seqExhausted = false;
    std::array<std::uint8_t, kWalHeaderSize> header{};

    while (offset < fileSize) {
        if (seqExhausted) {
            throw std::runtime_error(
                "WAL contains trailing data beyond maximum sequence number at offset " +
                std::to_string(offset));
        }

        const std::size_t headerBytes = file_->ReadUpTo(header.data(), header.size());
        if (headerBytes == 0U) {
            break;
        }
        if (headerBytes < header.size()) {
            if (!IsValidPartialHeaderPrefix(header.data(), headerBytes, expectedSeq)) {
                throw std::runtime_error("Corrupted WAL header prefix at offset " +
                                         std::to_string(offset));
            }
            stats.truncatedIncompleteTail = true;
            stats.truncatedBytes = fileSize - offset;
            file_->Truncate(offset);
            break;
        }

        const std::uint32_t magic = ReadU32LE(header.data());
        const std::uint8_t version = header[4];
        const std::uint8_t opRaw = header[5];
        const std::uint64_t seqNum = ReadU64LE(header.data() + 6);
        const std::uint32_t keyLen = ReadU32LE(header.data() + 14);
        const std::uint32_t valLen = ReadU32LE(header.data() + 18);
        const std::uint32_t storedHeaderCrc = ReadU32LE(header.data() + 22);
        const std::uint32_t storedPayloadCrc = ReadU32LE(header.data() + 26);

        const std::uint32_t computedHeaderCrc = ComputeCrc32(header.data(), 22U);
        if (computedHeaderCrc != storedHeaderCrc) {
            throw std::runtime_error("Corrupted WAL record header CRC at offset " +
                                     std::to_string(offset));
        }

        if (magic != kWalMagic || version != kWalVersion) {
            throw std::runtime_error("Invalid WAL magic or version at offset " +
                                     std::to_string(offset));
        }

        if (opRaw != static_cast<std::uint8_t>(WalOp::kPut) &&
            opRaw != static_cast<std::uint8_t>(WalOp::kDelete)) {
            throw std::runtime_error("Invalid WAL operation code at offset " +
                                     std::to_string(offset));
        }
        const auto op = static_cast<WalOp>(opRaw);

        if (op == WalOp::kDelete && valLen != 0U) {
            throw std::runtime_error("Corrupted DELETE record with non-zero value length at offset " +
                                     std::to_string(offset));
        }

        if (keyLen > kMaxKeySize || valLen > kMaxValueSize) {
            throw std::runtime_error("WAL record length exceeds limits at offset " +
                                     std::to_string(offset));
        }

        if (seqNum != expectedSeq) {
            throw std::runtime_error("Unexpected WAL sequence number at offset " +
                                     std::to_string(offset) + ": expected " +
                                     std::to_string(expectedSeq) + ", got " +
                                     std::to_string(seqNum));
        }

        const std::uint64_t payloadLen =
            static_cast<std::uint64_t>(keyLen) + static_cast<std::uint64_t>(valLen);
        const std::uint64_t remaining = fileSize - (offset + kWalHeaderSize);
        if (remaining < payloadLen) {
            // Header CRC passed, so EOF occurred mid-payload during an interrupted write.
            stats.truncatedIncompleteTail = true;
            stats.truncatedBytes = fileSize - offset;
            file_->Truncate(offset);
            break;
        }

        std::string key(keyLen, '\0');
        if (keyLen > 0U) {
            file_->ReadExact(reinterpret_cast<std::uint8_t*>(&key[0]), keyLen);
        }

        std::string value(valLen, '\0');
        if (valLen > 0U) {
            file_->ReadExact(reinterpret_cast<std::uint8_t*>(&value[0]), valLen);
        }

        std::uint32_t computedPayloadCrc = 0;
        if (keyLen > 0U) {
            computedPayloadCrc = UpdateCrc32(
                computedPayloadCrc, reinterpret_cast<const std::uint8_t*>(key.data()), keyLen);
        }
        if (valLen > 0U) {
            computedPayloadCrc = UpdateCrc32(
                computedPayloadCrc, reinterpret_cast<const std::uint8_t*>(value.data()), valLen);
        }
        if (computedPayloadCrc != storedPayloadCrc) {
            throw std::runtime_error("Corrupted WAL record payload CRC at offset " +
                                     std::to_string(offset));
        }

        if (onRecord) {
            onRecord(op, key, value);
        }

        offset += kWalHeaderSize + payloadLen;
        stats.recordsReplayed += 1;
        stats.lastSequenceNumber = seqNum;
        if (seqNum == std::numeric_limits<std::uint64_t>::max()) {
            seqExhausted = true;
        } else {
            expectedSeq = seqNum + 1;
        }
    }

    file_->Seek(offset);
    if (stats.truncatedIncompleteTail) {
        file_->Sync();
    }

    lastSeq_ = stats.lastSequenceNumber;
    recovered_ = true;
    return stats;
}

std::uint64_t BinaryWriteAheadLog::AppendPut(const std::string& key, const std::string& value) {
    return AppendRecord(WalOp::kPut, key, value);
}

std::uint64_t BinaryWriteAheadLog::AppendDelete(const std::string& key) {
    static const std::string kEmptyValue;
    return AppendRecord(WalOp::kDelete, key, kEmptyValue);
}

std::uint64_t BinaryWriteAheadLog::AppendRecord(WalOp op, const std::string& key,
                                                const std::string& value) {
    ValidateLengths(op, key.size(), value.size());

    std::lock_guard<std::mutex> lock(mutex_);

    const std::uint64_t preWriteSize = file_->Size();
    if (!recovered_ && preWriteSize > 0U) {
        throw std::logic_error("Recover() must be called before appending to an existing WAL");
    }

    if (lastSeq_ == std::numeric_limits<std::uint64_t>::max()) {
        throw std::overflow_error("WAL sequence number overflow");
    }

    const std::uint64_t nextSeq = lastSeq_ + 1;
    const std::uint32_t keyLen = static_cast<std::uint32_t>(key.size());
    const std::uint32_t valLen = static_cast<std::uint32_t>(value.size());

    std::vector<std::uint8_t> frame;
    frame.reserve(kWalHeaderSize + key.size() + value.size());

    AppendU32LE(frame, kWalMagic);
    AppendU8(frame, kWalVersion);
    AppendU8(frame, static_cast<std::uint8_t>(op));
    AppendU64LE(frame, nextSeq);
    AppendU32LE(frame, keyLen);
    AppendU32LE(frame, valLen);

    const std::uint32_t headerCrc = ComputeCrc32(frame.data(), 22U);
    AppendU32LE(frame, headerCrc);

    std::uint32_t payloadCrc = 0;
    if (keyLen > 0U) {
        payloadCrc =
            UpdateCrc32(payloadCrc, reinterpret_cast<const std::uint8_t*>(key.data()), keyLen);
    }
    if (valLen > 0U) {
        payloadCrc =
            UpdateCrc32(payloadCrc, reinterpret_cast<const std::uint8_t*>(value.data()), valLen);
    }
    AppendU32LE(frame, payloadCrc);

    frame.insert(frame.end(), reinterpret_cast<const std::uint8_t*>(key.data()),
                 reinterpret_cast<const std::uint8_t*>(key.data()) + keyLen);
    frame.insert(frame.end(), reinterpret_cast<const std::uint8_t*>(value.data()),
                 reinterpret_cast<const std::uint8_t*>(value.data()) + valLen);

    file_->Seek(preWriteSize);
    try {
        file_->WriteAll(frame.data(), frame.size());
        file_->Sync();
    } catch (...) {
        // Roll back any partial record bytes so the WAL stays cleanly framed.
        (void)file_->TryTruncate(preWriteSize);
        throw;
    }

    lastSeq_ = nextSeq;
    recovered_ = true;
    return nextSeq;
}

std::uint64_t BinaryWriteAheadLog::LastSequenceNumber() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return lastSeq_;
}

std::uint64_t BinaryWriteAheadLog::FileSizeBytes() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return file_->Size();
}

}  // namespace kvstore
