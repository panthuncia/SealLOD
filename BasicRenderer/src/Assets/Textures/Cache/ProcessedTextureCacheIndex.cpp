#include "Assets/Textures/Cache/ProcessedTextureCache.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <BasicRenderer/Assets/CachePaths.h>

namespace br::processed_texture_cache {

namespace {

constexpr std::uint32_t kLongestPath = 32767; // Windows'

// Every processed texture's header, in one file. A warm load otherwise opens each of
// thousands of cache files just to read its first bytes, and under a virtual filesystem
// every open waits on one process-wide lock. Cache file names contain their key, so a
// header can only change with the format version, which loading checks.
//
// Entries from earlier runs are immutable, so hits take no lock (until one is forgotten, which only a damaged file causes).
class HeaderIndex {
public:
    static HeaderIndex& Get() {
        static HeaderIndex index;
        return index;
    }

    // The index if something has read a header, null otherwise.
    static const HeaderIndex* Opened() { return s_opened.load(std::memory_order_acquire); }

    ~HeaderIndex() {
        s_opened.store(nullptr, std::memory_order_release);
        Save();
    }

    void Save() const {
        std::shared_lock lock(m_recordedMutex);
        if (!m_enabled || (m_recorded.empty() && m_forgotten.empty())) return;
        std::filesystem::path temporary(m_file);
        temporary += L".tmp";
        {
            std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
            if (!out) return;
            // Sorted by path, so the same entries always produce the same file.
            std::vector<const std::pair<const std::wstring, FileHeader>*> entries;
            entries.reserve(m_loaded.size() + m_recorded.size());
            for (const auto& entry : m_loaded) {
                if (!m_forgotten.contains(entry.first)) entries.push_back(&entry);
            }
            for (const auto& entry : m_recorded) entries.push_back(&entry);
            std::ranges::sort(entries, [](const auto* a, const auto* b) { return a->first < b->first; });
            for (const auto* entry : entries) {
                const auto& [path, header] = *entry;
                const auto pathLength = static_cast<std::uint32_t>(path.size());
                out.write(reinterpret_cast<const char*>(&pathLength), sizeof(pathLength));
                out.write(reinterpret_cast<const char*>(path.data()), pathLength * sizeof(wchar_t));
                out.write(reinterpret_cast<const char*>(&header), sizeof(header));
            }
            if (!out) return;
        }
        std::error_code error;
        std::filesystem::rename(temporary, m_file, error);
        if (error) std::filesystem::remove(temporary, error);
    }

    [[nodiscard]] bool Find(const std::wstring& path, FileHeader& header) const {
        if (!m_enabled) return false;
        if (const auto loaded = m_loaded.find(path); loaded != m_loaded.end() && !Forgotten(path)) {
            header = loaded->second;
            return true;
        }
        std::shared_lock lock(m_recordedMutex);
        const auto recorded = m_recorded.find(path);
        if (recorded == m_recorded.end()) return false;
        header = recorded->second;
        return true;
    }

    void Record(const std::wstring& path, const FileHeader& header) {
        if (!m_enabled || (m_loaded.contains(path) && !Forgotten(path))) return;
        std::unique_lock lock(m_recordedMutex);
        m_recorded.insert_or_assign(path, header);
    }

    void Forget(const std::wstring& path) {
        std::unique_lock lock(m_recordedMutex);
        m_recorded.erase(path);
        m_forgotten.insert(path);
        m_anyForgotten.store(true, std::memory_order_release);
    }

private:
    [[nodiscard]] bool Forgotten(const std::wstring& path) const {
        if (!m_anyForgotten.load(std::memory_order_acquire)) return false;
        std::shared_lock lock(m_recordedMutex);
        return m_forgotten.contains(path);
    }

    HeaderIndex() : m_file(GetCacheFilePath(L"processed_header_index.bin", L"textures")) {
        m_enabled = !EnvironmentIs("SARP_RESOLVE_INDEX", "0");
        if (m_enabled && !EnvironmentIs("SARP_RESOLVE_INDEX_REBUILD", "1")) Load();
        s_opened.store(this, std::memory_order_release);
    }

    [[nodiscard]] static bool EnvironmentIs(const char* name, const char* expected) {
        char* value = nullptr;
        std::size_t length = 0;
        bool matches = false;
        if (_dupenv_s(&value, &length, name) == 0 && value) matches = std::string(value) == expected;
        std::free(value);
        return matches;
    }

    // The size of each file beside the index, by name, from one listing of the directory: no file is opened.
    [[nodiscard]] static std::optional<std::unordered_map<std::wstring, std::uint64_t>> ListFiles(const std::filesystem::path& directory) {
        std::unordered_map<std::wstring, std::uint64_t> sizes;
        std::error_code error;
        std::filesystem::directory_iterator it(directory, error);
        if (error) return std::nullopt;
        for (const std::filesystem::directory_iterator end; it != end;) {
            std::error_code entryError;
            const std::uint64_t size = it->file_size(entryError);
            if (!entryError) sizes.emplace(it->path().filename().wstring(), size);
            it.increment(error);
            if (error) return std::nullopt;
        }
        return sizes;
    }

    // Entries of files that are gone or shorter than their header says are left out, so such a file is a miss and is built again.
    void Load() {
        const std::filesystem::path directory = std::filesystem::path(m_file).parent_path();
        std::ifstream in(std::filesystem::path(m_file), std::ios::binary);
        if (!in) return;
        const auto files = ListFiles(directory);
        std::uint32_t pathLength = 0;
        std::wstring path;
        FileHeader header{};
        while (in.read(reinterpret_cast<char*>(&pathLength), sizeof(pathLength))) {
            if (pathLength > kLongestPath) break; // damaged: so is all that follows
            path.resize(pathLength);
            if (!in.read(reinterpret_cast<char*>(path.data()), pathLength * sizeof(wchar_t)) ||
                !in.read(reinterpret_cast<char*>(&header), sizeof(header))) break;
            if (!Valid(header)) continue;
            if (const std::filesystem::path file(path); files && file.parent_path() == directory) {
                const auto found = files->find(file.filename().wstring());
                if (found == files->end() || !Fits(header, found->second)) continue;
            }
            m_loaded.emplace(path, header);
        }
    }

    static inline std::atomic<const HeaderIndex*> s_opened{ nullptr };

    std::wstring m_file;
    bool m_enabled = false;
    std::unordered_map<std::wstring, FileHeader> m_loaded;
    mutable std::shared_mutex m_recordedMutex;
    std::unordered_map<std::wstring, FileHeader> m_recorded;
    std::unordered_set<std::wstring> m_forgotten; // of m_loaded: entries that no longer count
    std::atomic<bool> m_anyForgotten{ false };
};

}

void ForgetHeader(const std::wstring& path) { HeaderIndex::Get().Forget(path); }

void SaveHeaderIndex() {
    if (const HeaderIndex* index = HeaderIndex::Opened()) index->Save();
}

bool ReadHeader(const std::wstring& path, FileHeader& header, std::string* error) {
    if (error) error->clear();
    if (HeaderIndex::Get().Find(path, header)) return true;
    const auto fail = [&](const char* why) {
        if (error) *error = why;
        return false;
    };
    std::ifstream file(std::filesystem::path(path), std::ios::binary);
    if (!file) return fail("failed to open conditioned texture cache file");
    if (!file.read(reinterpret_cast<char*>(&header), sizeof(header))) return fail("failed to read conditioned texture cache header");
    if (!Valid(header)) return fail("conditioned texture cache header is invalid");
    file.seekg(0, std::ios::end);
    const std::streamoff size = file.tellg();
    if (size < 0 || !Fits(header, static_cast<std::uint64_t>(size))) {
        return fail("conditioned texture cache file is shorter than its header says");
    }
    HeaderIndex::Get().Record(path, header);
    return true;
}

}
