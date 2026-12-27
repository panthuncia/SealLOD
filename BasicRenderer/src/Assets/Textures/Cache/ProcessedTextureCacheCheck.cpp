#include "Assets/Textures/Cache/ProcessedTextureCache.h"

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <BasicRenderer/Assets/CachePaths.h>
#include <ORGModuleServices/ShaderStore.h>

namespace br::processed_texture_cache {

namespace {

std::atomic<std::uint64_t> s_filesRead{ 0 };

[[nodiscard]] std::optional<std::vector<std::byte>> ReadBytes(const std::filesystem::path& path, std::uint64_t size) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return std::nullopt;
    std::vector<std::byte> bytes(static_cast<std::size_t>(size));
    if (!file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) return std::nullopt;
    return bytes;
}

// A file as it was when its checksum was found right.
struct Stamp {
    std::uint64_t size = 0;
    std::int64_t writeTime = 0;
    bool operator==(const Stamp&) const = default;
};

[[nodiscard]] std::optional<Stamp> StampOf(const std::filesystem::path& path) {
    std::error_code error;
    const std::filesystem::directory_entry entry(path, error);
    if (error) return std::nullopt;
    Stamp stamp;
    stamp.size = entry.file_size(error);
    if (error) return std::nullopt;
    stamp.writeTime = entry.last_write_time(error).time_since_epoch().count();
    if (error) return std::nullopt;
    return stamp;
}

// The files whose checksum was right, by name, kept beside them so that the next run reads only what changed. The list ends
// with its own hash; one that is damaged counts as empty, and every file is read again.
class VerifiedFiles {
public:
    static VerifiedFiles& Get() {
        static VerifiedFiles files;
        return files;
    }

    // The list if something was verified, null otherwise.
    static VerifiedFiles* Opened() { return s_opened.load(std::memory_order_acquire); }

    ~VerifiedFiles() {
        s_opened.store(nullptr, std::memory_order_release);
        Save();
    }

    [[nodiscard]] bool Contains(const std::wstring& name, const Stamp& stamp) const {
        std::lock_guard lock(m_mutex);
        if (const auto found = m_recorded.find(name); found != m_recorded.end()) return found->second == stamp;
        const auto found = m_loaded.find(name);
        return found != m_loaded.end() && found->second == stamp;
    }

    void Record(const std::wstring& name, const Stamp& stamp) {
        std::lock_guard lock(m_mutex);
        m_recorded.insert_or_assign(name, stamp);
    }

    void Save() const {
        std::lock_guard lock(m_mutex);
        if (m_recorded.empty()) return;
        // Read again: another process that shares the cache (a preprocessor shard) may have written its own meanwhile.
        Stamps stamps = Load();
        for (const auto& [name, stamp] : m_recorded) stamps.insert_or_assign(name, stamp);
        std::error_code error;
        std::erase_if(stamps, [&](const auto& entry) { return !std::filesystem::exists(m_file.parent_path() / entry.first, error); });

        std::string bytes;
        const auto put = [&bytes](const auto& value) { bytes.append(reinterpret_cast<const char*>(&value), sizeof(value)); };
        put(kMagicAndVersion);
        for (const auto& [name, stamp] : stamps) {
            put(static_cast<std::uint32_t>(name.size()));
            bytes.append(reinterpret_cast<const char*>(name.data()), name.size() * sizeof(wchar_t));
            put(stamp.size);
            put(stamp.writeTime);
        }
        const auto hash = org::services::HashShaderBytes(std::as_bytes(std::span(bytes)));
        put(hash.high);
        put(hash.low);

        std::filesystem::path temporary = m_file;
        temporary += L".tmp";
        {
            std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
            if (!out.write(bytes.data(), static_cast<std::streamsize>(bytes.size())).flush()) return;
        }
        std::filesystem::rename(temporary, m_file, error);
        if (error) std::filesystem::remove(temporary, error);
    }

private:
    using Stamps = std::map<std::wstring, Stamp>;
    static constexpr std::uint64_t kMagicAndVersion = 0x0000000156585450ull; // 'PTXV', 1

    VerifiedFiles() : m_file(GetCacheFilePath(L"processed_verified.bin", L"textures")) {
        const char* full = std::getenv("BR_TEXTURE_CACHE_FULL_CHECK");
        if (!full || std::string_view(full) != "1") m_loaded = Load();
        s_opened.store(this, std::memory_order_release);
    }

    [[nodiscard]] Stamps Load() const {
        std::error_code error;
        const std::uint64_t size = std::filesystem::file_size(m_file, error);
        constexpr std::size_t kHashSize = 2 * sizeof(std::uint64_t);
        if (error || size < sizeof(kMagicAndVersion) + kHashSize) return {};
        const auto bytes = ReadBytes(m_file, size);
        if (!bytes) return {};
        const std::size_t end = bytes->size() - kHashSize;
        org::services::ShaderStoreHash stored;
        std::memcpy(&stored.high, bytes->data() + end, sizeof(stored.high));
        std::memcpy(&stored.low, bytes->data() + end + sizeof(stored.high), sizeof(stored.low));
        if (!(org::services::HashShaderBytes(std::span(*bytes).first(end)) == stored)) return {};

        std::size_t at = 0;
        const auto take = [&](void* to, std::size_t count) {
            if (count > end - at) return false;
            std::memcpy(to, bytes->data() + at, count);
            at += count;
            return true;
        };
        std::uint64_t magicAndVersion = 0;
        if (!take(&magicAndVersion, sizeof(magicAndVersion)) || magicAndVersion != kMagicAndVersion) return {};
        Stamps stamps;
        while (at < end) {
            std::uint32_t length = 0;
            if (!take(&length, sizeof(length)) || length > (end - at) / sizeof(wchar_t)) return {};
            std::wstring name(length, L'\0');
            Stamp stamp;
            if (!take(name.data(), length * sizeof(wchar_t)) || !take(&stamp.size, sizeof(stamp.size)) ||
                !take(&stamp.writeTime, sizeof(stamp.writeTime))) return {};
            stamps.insert_or_assign(std::move(name), stamp);
        }
        return stamps;
    }

    static inline std::atomic<VerifiedFiles*> s_opened{ nullptr };

    std::filesystem::path m_file;
    Stamps m_loaded; // by earlier runs; empty when every file is to be read
    mutable std::mutex m_mutex;
    Stamps m_recorded; // by this run
};

}

FileTrailer MakeTrailer(std::span<const std::byte> contents) {
    const auto hash = org::services::HashShaderBytes(contents);
    FileTrailer trailer{};
    trailer.hashHigh = hash.high;
    trailer.hashLow = hash.low;
    return trailer;
}

FileState CheckFile(std::span<const std::byte> file) {
    FileHeader header{};
    if (file.size() < sizeof(header)) return FileState::Damaged;
    std::memcpy(&header, file.data(), sizeof(header));
    if (!Valid(header) || !Fits(header, file.size())) return FileState::Damaged;
    const auto end = static_cast<std::size_t>(header.dataOffset + header.dataSizeBytes);
    if (file.size() == end) return FileState::NoChecksum;
    if (file.size() - end != sizeof(FileTrailer)) return FileState::Damaged;
    const FileTrailer expected = MakeTrailer(file.first(end));
    return std::memcmp(&expected, file.data() + end, sizeof(expected)) == 0 ? FileState::Intact : FileState::Damaged;
}

bool VerifyFile(const std::wstring& path) {
    const std::filesystem::path file(path);
    const std::wstring name = file.filename().wstring();
    VerifiedFiles& verified = VerifiedFiles::Get();
    const auto stamp = StampOf(file);
    if (!stamp) return false;
    if (verified.Contains(name, *stamp)) return true;

    const auto bytes = ReadBytes(file, stamp->size);
    if (!bytes) return false;
    ++s_filesRead;
    switch (CheckFile(*bytes)) {
    case FileState::Intact:
        verified.Record(name, *stamp);
        return true;
    case FileState::NoChecksum: {
        const FileTrailer trailer = MakeTrailer(*bytes);
        // At its place rather than appended, so two processes that do this at once leave one trailer.
        std::fstream out(file, std::ios::binary | std::ios::in | std::ios::out);
        out.seekp(static_cast<std::streamoff>(bytes->size()));
        out.write(reinterpret_cast<const char*>(&trailer), sizeof(trailer));
        out.close();
        if (out) {
            if (const auto sealed = StampOf(file)) verified.Record(name, *sealed);
        }
        return true;
    }
    case FileState::Damaged: break;
    }
    return false;
}

void DiscardFile(const std::wstring& path) {
    std::error_code error;
    std::filesystem::remove(std::filesystem::path(path), error);
    ForgetHeader(path);
}

void SaveVerifiedFiles() {
    if (const VerifiedFiles* files = VerifiedFiles::Opened()) files->Save();
}

std::uint64_t VerifiedFileReads() { return s_filesRead.load(); }

}
