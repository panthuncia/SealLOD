#include <atomic>
#include <BasicRenderer/Assets/TexturePipeline.h>
#include "BasicRenderer/Assets/Import/NifLoader.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <cstddef>
#include <optional>
#include <shared_mutex>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <nlohmann/json.hpp>
#include <ORGModuleServices/PathText.h>
#include <spdlog/spdlog.h>
#include <tracy/Tracy.hpp>
#include <BasicTelemetry/Tracy.h>

#include <BasicRenderer/Assets/Import/BRNiflyClient.h>
#include <BasicRenderer/Assets/CachePack.h>
#include <BasicRenderer/Assets/Import/CLodCache.h>
#include "Assets/Cache/Skeleton/SkeletonArtifactCache.h"
#include "BasicRenderer/Assets/USD/USDLoader.h"
#include <BasicRenderer/Assets/Import/USDGeometryExtractor.h>
#include "BasicRenderer/Scene/Animation/Skeleton.h"
#include "Assets/Textures/Processing/TextureProcessingManager.h"
#include "BasicRenderer/Assets/Material.h"
#include "BasicRenderer/Assets/Geometry/Mesh.h"
#include "BasicRenderer/Assets/Texture.h"
#include <BasicRenderer/Assets/CachePaths.h>
#include <BasicRenderer/Generated/NifConverterFingerprint.h>
#include "Utilities/Utilities.h"

namespace NifLoader {
namespace {

namespace fs = std::filesystem;
using json = nlohmann::json;
constexpr std::string_view kNifMetaCacheSuffix = ".nifmeta";
constexpr std::string_view kObjectReyesConfigVersion = "40";
constexpr std::string_view kNifTreeWindCacheVersion = "4";

std::uint64_t ElapsedMs(std::chrono::steady_clock::time_point begin, std::chrono::steady_clock::time_point end)
{
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(end - begin).count());
}

void AccumulateBRNiflyChildTimingStats(LoadTimingStats& stats, const BRNiflyClient::TimingStats& brniflyTiming)
{
    stats.brniflyClientPersistentStartMs += brniflyTiming.clientPersistentStartMs;
    stats.brniflyClientWriteRequestMs += brniflyTiming.clientWriteRequestMs;
    stats.brniflyClientWaitResponseMs += brniflyTiming.clientWaitResponseMs;
    stats.brniflyClientWaitFirstByteMs += brniflyTiming.clientWaitFirstByteMs;
    stats.brniflyClientWaitMoreResponseMs += brniflyTiming.clientWaitMoreResponseMs;
    stats.brniflyClientReadResponseMs += brniflyTiming.clientReadResponseMs;
    stats.brniflyClientResponseBytes += brniflyTiming.clientResponseBytes;
    stats.brniflyClientResponseChunks += brniflyTiming.clientResponseChunks;
    stats.brniflyClientSharedMemoryReadMs += brniflyTiming.clientSharedMemoryReadMs;
    stats.brniflyClientParseJsonMs += brniflyTiming.clientParseJsonMs;
    stats.brniflyChildLoadNiflyApiMs += brniflyTiming.childLoadNiflyApiMs;
    stats.brniflyChildNiflyLoadMs += brniflyTiming.childNiflyLoadMs;
    stats.brniflyChildGetGameNameMs += brniflyTiming.childGetGameNameMs;
    stats.brniflyChildReadNodesMs += brniflyTiming.childReadNodesMs;
    stats.brniflyChildReadShapesMs += brniflyTiming.childReadShapesMs;
    stats.brniflyChildReadExtraDataMs += brniflyTiming.childReadExtraDataMs;
    stats.brniflyChildDestroyNifMs += brniflyTiming.childDestroyNifMs;
    stats.brniflyChildConvertShapesToUsdMs += brniflyTiming.childConvertShapesToUsdMs;
    stats.brniflyChildUsdExportToStringMs += brniflyTiming.childUsdExportToStringMs;
    stats.brniflyChildHashAndResponseMs += brniflyTiming.childHashAndResponseMs;
    stats.brniflyChildSharedMemoryCreateMs += brniflyTiming.childSharedMemoryCreateMs;
    stats.brniflyChildJsonDumpMs += brniflyTiming.childJsonDumpMs;
}

std::string ReadEnvironmentString(const char* name)
{
    char* value = nullptr;
    size_t valueSize = 0;
    if (_dupenv_s(&value, &valueSize, name) != 0 || value == nullptr) {
        return {};
    }

    std::string result(value);
    std::free(value);
    return result;
}

std::string Hex64(std::uint64_t value)
{
    std::ostringstream out;
    out << std::hex;
    out.width(16);
    out.fill('0');
    out << value;
    return out.str();
}

std::uint64_t Fnv1a64(std::string_view text)
{
    std::uint64_t hash = 14695981039346656037ull;
    for (unsigned char ch : text) {
        hash ^= ch;
        hash *= 1099511628211ull;
    }
    return hash;
}

std::string NormalizeNifCacheKey(std::string_view cacheKey)
{
    std::string normalized;
    normalized.reserve(cacheKey.size());
    for (unsigned char ch : cacheKey) {
        char out = static_cast<char>(ch);
        if (out == '/') {
            out = '\\';
        }
        normalized.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(out))));
    }

    while (!normalized.empty() && (normalized.front() == '\\' || normalized.front() == '/')) {
        normalized.erase(normalized.begin());
    }
    return normalized;
}

std::vector<std::string> MergeTextureSearchRoots(
    const std::vector<std::string>& packageRoots,
    const std::vector<std::string>& additionalRoots)
{
    std::vector<std::string> roots;
    roots.reserve(packageRoots.size() + additionalRoots.size());
    auto append = [&](const std::string& root) {
        if (!root.empty() && std::find(roots.begin(), roots.end(), root) == roots.end()) {
            roots.push_back(root);
        }
    };
    for (const std::string& root : packageRoots) {
        append(root);
    }
    for (const std::string& root : additionalRoots) {
        append(root);
    }
    return roots;
}

std::string TextureSearchRootsHash(const std::vector<std::string>& roots)
{
    std::string key = "texture-roots:";
    for (const std::string& root : roots) {
        key.append(root);
        key.push_back('\n');
    }
    return Hex64(Fnv1a64(key));
}

std::string NormalizeObjectReyesWhitelistPath(std::string_view path)
{
    std::string normalized;
    normalized.reserve(path.size());
    for (unsigned char ch : path) {
        char out = static_cast<char>(std::tolower(ch));
        if (out == '\\') {
            out = '/';
        }
        normalized.push_back(out);
    }

    while (!normalized.empty() && normalized.front() == '/') {
        normalized.erase(normalized.begin());
    }
    return normalized;
}

std::string NormalizeObjectReyesNifWhitelistPath(std::string_view path)
{
    std::string normalized = NormalizeObjectReyesWhitelistPath(path);
    constexpr std::string_view meshesPrefix = "meshes/";
    if (normalized.starts_with(meshesPrefix)) {
        normalized.erase(0, meshesPrefix.size());
    }
    return normalized;
}

std::string NormalizeObjectReyesHeightAtlasStorageSetting(std::string_view text)
{
    std::string normalized;
    normalized.reserve(text.size());
    for (unsigned char ch : text) {
        normalized.push_back(ch == '-' || ch == ' '
            ? '_'
            : static_cast<char>(std::tolower(ch)));
    }
    if (normalized == "r16" ||
        normalized == "r16_unorm" ||
        normalized == "r16_unorm_mips" ||
        normalized == "r16unormmips" ||
        normalized == "legacy" ||
        normalized == "old") {
        return "r16_unorm_mips";
    }
    if (normalized == "r8" ||
        normalized == "r8_unorm" ||
        normalized == "r8_unorm_nomips" ||
        normalized == "r8u" ||
        normalized == "r8u_nomips") {
        return "r8_unorm";
    }
    if (!normalized.empty() &&
        normalized != "bc4u" &&
        normalized != "bc4_unorm" &&
        normalized != "bc4_unorm_nomips" &&
        normalized != "bc4u_nomips") {
        spdlog::warn("Object Reyes heightAtlasStorage='{}' is unknown; using 'r8_unorm'.", text);
    }
    return normalized == "bc4u" ||
            normalized == "bc4_unorm" ||
            normalized == "bc4_unorm_nomips" ||
            normalized == "bc4u_nomips"
        ? "bc4u"
        : "r8_unorm";
}

struct ObjectReyesConfig
{
    struct BakedHeightMaterialEntry
    {
        std::string nifPath;
        std::vector<std::string> materialTexturePaths;
    };

    std::unordered_set<std::string> nifPaths;
    std::unordered_set<std::string> texturePaths;
    std::unordered_set<std::string> surfaceSamplingNifPaths;
    std::unordered_set<std::string> surfaceSamplingTexturePaths;
    std::unordered_set<std::string> bakedHeightNifPaths;
    std::unordered_set<std::string> triplanarProjectionNifPaths;
    std::unordered_set<std::string> triplanarProjectionTexturePaths;
    std::unordered_set<std::string> tripleTapStochasticNifPaths;
    std::unordered_set<std::string> tripleTapStochasticTexturePaths;
    std::unordered_map<std::string, float> displacementScaleOverrides;
    std::vector<BakedHeightMaterialEntry> bakedHeightMaterials;
    std::string surfaceSamplingMode;
    bool surfaceSamplingIncludeSelected = false;
    bool triplanarProjectionIncludeSelected = false;
    bool tripleTapStochasticIncludeSelected = false;
    std::uint32_t atlasBakeResolution = 4096u;
    std::uint32_t atlasBakePaddingTexels = 8u;
    std::string heightAtlasStorage = "r8_unorm";
    std::string contentHash = Hex64(Fnv1a64("object-reyes:v1:missing"));
    bool loaded = false;
};

std::optional<fs::path> FindObjectReyesConfigPath()
{
    std::error_code ec;

    auto findFromRoot = [&](fs::path current) -> std::optional<fs::path> {
        for (;;) {
            const fs::path candidate = current / "config" / "object_reyes.json";
            if (fs::exists(candidate, ec) && !ec) {
                return candidate;
            }
            const fs::path flatCandidate = current / "object_reyes.json";
            if (fs::exists(flatCandidate, ec) && !ec) {
                return flatCandidate;
            }
            if (!current.has_parent_path() || current.parent_path() == current) {
                break;
            }
            current = current.parent_path();
        }
        return std::nullopt;
    };

    if (const std::string overridePath = ReadEnvironmentString("SARP_OBJECT_REYES_CONFIG"); !overridePath.empty()) {
        fs::path candidate = fs::path(overridePath);
        if (candidate.is_relative()) {
            if (auto current = fs::current_path(ec); !ec) {
                candidate = current / candidate;
            }
        }
        if (fs::exists(candidate, ec) && !ec) {
            return candidate;
        }
        spdlog::warn("SARP_OBJECT_REYES_CONFIG='{}' does not point to an existing Object Reyes config.", overridePath);
    }

    if (auto current = fs::current_path(ec); !ec) {
        if (auto found = findFromRoot(current)) {
            return found;
        }
    }

    std::array<wchar_t, MAX_PATH> modulePath{};
    const DWORD moduleLength = GetModuleFileNameW(nullptr, modulePath.data(), static_cast<DWORD>(modulePath.size()));
    if (moduleLength > 0 && moduleLength < modulePath.size()) {
        const fs::path moduleDir = fs::path(modulePath.data()).parent_path();
        if (auto found = findFromRoot(moduleDir)) {
            return found;
        }
    }

    return std::nullopt;
}

ObjectReyesConfig LoadObjectReyesConfig()
{
    ObjectReyesConfig config;
    const auto path = FindObjectReyesConfigPath();
    if (!path) {
        return config;
    }

    std::ifstream in(*path);
    if (!in) {
        spdlog::warn("Object Reyes config '{}' could not be opened.", path->string());
        return config;
    }

    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    try {
        const json doc = json::parse(text);
        auto readTexturePathArray = [](const json& node, std::unordered_set<std::string>& out) {
            if (!node.is_array()) {
                return;
            }
            for (const auto& value : node) {
                if (value.is_string()) {
                    const std::string normalized = NormalizeObjectReyesWhitelistPath(value.get<std::string>());
                    if (!normalized.empty()) {
                        out.insert(normalized);
                    }
                }
            }
        };
        auto readNifPathArray = [](const json& node, std::unordered_set<std::string>& out) {
            if (!node.is_array()) {
                return;
            }
            for (const auto& value : node) {
                if (value.is_string()) {
                    const std::string normalized = NormalizeObjectReyesNifWhitelistPath(value.get<std::string>());
                    if (!normalized.empty()) {
                        out.insert(normalized);
                    }
                }
            }
        };

        if (const auto nifPaths = doc.find("nifPaths"); nifPaths != doc.end()) {
            readNifPathArray(*nifPaths, config.nifPaths);
        }
        readTexturePathArray(doc.value("texturePaths", json::array()), config.texturePaths);
        if (const auto overrides = doc.find("displacementScaleOverrides");
            overrides != doc.end() && overrides->is_object()) {
            for (auto it = overrides->begin(); it != overrides->end(); ++it) {
                const std::string normalized = NormalizeObjectReyesWhitelistPath(it.key());
                if (normalized.empty() || !it.value().is_number()) {
                    continue;
                }
                const float scale = it.value().get<float>();
                if (!std::isfinite(scale) || scale < 0.0f) {
                    spdlog::warn(
                        "Object Reyes displacementScaleOverrides['{}']={} is invalid; ignoring.",
                        it.key(),
                        scale);
                    continue;
                }
                config.displacementScaleOverrides[normalized] = scale;
            }
        }
        if (const auto storage = doc.find("heightAtlasStorage"); storage != doc.end() && storage->is_string()) {
            config.heightAtlasStorage = NormalizeObjectReyesHeightAtlasStorageSetting(storage->get<std::string>());
        }
        auto readBakedHeightObject = [&](const json& bakedHeight) {
            if (const auto nifPaths = bakedHeight.find("nifPaths"); nifPaths != bakedHeight.end() && nifPaths->is_array()) {
                std::unordered_set<std::string> bakedHeightNifPaths;
                readNifPathArray(*nifPaths, bakedHeightNifPaths);
                for (std::string nifPath : bakedHeightNifPaths) {
                    if (!nifPath.empty()) {
                        config.bakedHeightNifPaths.insert(nifPath);
                        config.bakedHeightMaterials.push_back(ObjectReyesConfig::BakedHeightMaterialEntry{
                            .nifPath = std::move(nifPath),
                            .materialTexturePaths = {}
                        });
                    }
                }
            }
            if (const auto entries = bakedHeight.find("entries"); entries != bakedHeight.end() && entries->is_array()) {
                for (const auto& entryNode : *entries) {
                    if (!entryNode.is_object()) {
                        continue;
                    }
                    ObjectReyesConfig::BakedHeightMaterialEntry entry{};
                    entry.nifPath = NormalizeObjectReyesNifWhitelistPath(entryNode.value("nifPath", std::string{}));
                    const json textureArray = entryNode.contains("materialTexturePaths")
                        ? entryNode.at("materialTexturePaths")
                        : entryNode.value("texturePaths", json::array());
                    std::unordered_set<std::string> uniqueTextures;
                    readTexturePathArray(textureArray, uniqueTextures);
                    entry.materialTexturePaths.assign(uniqueTextures.begin(), uniqueTextures.end());
                    std::sort(entry.materialTexturePaths.begin(), entry.materialTexturePaths.end());
                    if (!entry.nifPath.empty()) {
                        config.bakedHeightNifPaths.insert(entry.nifPath);
                        config.bakedHeightMaterials.push_back(std::move(entry));
                    }
                }
            }
            if (const auto atlasBake = bakedHeight.find("atlasBake");
                atlasBake != bakedHeight.end() && atlasBake->is_object()) {
                config.atlasBakeResolution = atlasBake->value("resolution", config.atlasBakeResolution);
                config.atlasBakePaddingTexels = atlasBake->value("paddingTexels", config.atlasBakePaddingTexels);
            }
        };

        if (const auto bakedHeight = doc.find("bakedHeight"); bakedHeight != doc.end() && bakedHeight->is_object()) {
            readBakedHeightObject(*bakedHeight);
        }
        if (const auto triplanarProjection = doc.find("triplanarProjection");
            triplanarProjection != doc.end() && triplanarProjection->is_object()) {
            config.triplanarProjectionIncludeSelected =
                triplanarProjection->value("includeSelected", config.triplanarProjectionIncludeSelected);
            if (const auto nifPaths = triplanarProjection->find("nifPaths"); nifPaths != triplanarProjection->end()) {
                readNifPathArray(*nifPaths, config.triplanarProjectionNifPaths);
            }
            readTexturePathArray(
                triplanarProjection->value("texturePaths", json::array()),
                config.triplanarProjectionTexturePaths);
        }
        if (const auto surfaceSampling = doc.find("surfaceSampling"); surfaceSampling != doc.end() && surfaceSampling->is_object()) {
            config.surfaceSamplingMode = surfaceSampling->value("mode", std::string{});
            config.surfaceSamplingIncludeSelected = surfaceSampling->value("includeSelected", config.surfaceSamplingIncludeSelected);
            if (const auto nifPaths = surfaceSampling->find("nifPaths"); nifPaths != surfaceSampling->end()) {
                readNifPathArray(*nifPaths, config.surfaceSamplingNifPaths);
            }
            readTexturePathArray(surfaceSampling->value("texturePaths", json::array()), config.surfaceSamplingTexturePaths);
            if (const auto atlasBake = surfaceSampling->find("atlasBake");
                atlasBake != surfaceSampling->end() && atlasBake->is_object()) {
                config.atlasBakeResolution = atlasBake->value("resolution", config.atlasBakeResolution);
                config.atlasBakePaddingTexels = atlasBake->value("paddingTexels", config.atlasBakePaddingTexels);
                if (config.atlasBakeResolution < 256u || config.atlasBakeResolution > 8192u) {
                    spdlog::warn(
                        "Object Reyes surfaceSampling.atlasBake.resolution={} is invalid; using 4096.",
                        config.atlasBakeResolution);
                    config.atlasBakeResolution = 4096u;
                }
                if (config.atlasBakePaddingTexels > 64u) {
                    spdlog::warn(
                        "Object Reyes surfaceSampling.atlasBake.paddingTexels={} is invalid; using 8.",
                        config.atlasBakePaddingTexels);
                    config.atlasBakePaddingTexels = 8u;
                }
            }
            if (const auto bakedHeight = surfaceSampling->find("bakedHeight");
                bakedHeight != surfaceSampling->end() && bakedHeight->is_object()) {
                readBakedHeightObject(*bakedHeight);
            }
            if (const auto tripleTap = surfaceSampling->find("tripleTapStochastic");
                tripleTap != surfaceSampling->end() && tripleTap->is_object()) {
                config.tripleTapStochasticIncludeSelected =
                    tripleTap->value("includeSelected", config.tripleTapStochasticIncludeSelected);
                if (const auto nifPaths = tripleTap->find("nifPaths"); nifPaths != tripleTap->end()) {
                    readNifPathArray(*nifPaths, config.tripleTapStochasticNifPaths);
                }
                readTexturePathArray(
                    tripleTap->value("texturePaths", json::array()),
                    config.tripleTapStochasticTexturePaths);
            }
        }
        if (const std::string envStorage = ReadEnvironmentString("SARP_OBJECT_REYES_HEIGHT_ATLAS_STORAGE");
            !envStorage.empty()) {
            config.heightAtlasStorage = NormalizeObjectReyesHeightAtlasStorageSetting(envStorage);
        }
        if (config.atlasBakeResolution < 256u || config.atlasBakeResolution > 8192u) {
            spdlog::warn(
                "Object Reyes atlasBake.resolution={} is invalid; using 4096.",
                config.atlasBakeResolution);
            config.atlasBakeResolution = 4096u;
        }
        if (config.atlasBakePaddingTexels > 64u) {
            spdlog::warn(
                "Object Reyes atlasBake.paddingTexels={} is invalid; using 8.",
                config.atlasBakePaddingTexels);
            config.atlasBakePaddingTexels = 8u;
        }
        config.loaded = true;
        config.contentHash = Hex64(Fnv1a64(
            std::string("object-reyes:v1:") +
            text +
            "|heightAtlasStorage=" +
            config.heightAtlasStorage));
        spdlog::info(
            "Loaded Object Reyes config '{}' ({} opt-in nif path(s), {} opt-in texture path(s), displacementScaleOverrides={}, surfaceSampling mode='{}', includeSelected={}, {} surface nif path(s), {} surface texture path(s), bakedHeight nifs={}, bakedHeight entries={}, triplanarProjection nifs={}, textures={}, includeSelected={}, tripleTapStochastic nifs={}, textures={}, includeSelected={}, atlasBake resolution={}, paddingTexels={}, heightAtlasStorage={}, hash={}).",
            path->string(),
            config.nifPaths.size(),
            config.texturePaths.size(),
            config.displacementScaleOverrides.size(),
            config.surfaceSamplingMode,
            config.surfaceSamplingIncludeSelected,
            config.surfaceSamplingNifPaths.size(),
            config.surfaceSamplingTexturePaths.size(),
            config.bakedHeightNifPaths.size(),
            config.bakedHeightMaterials.size(),
            config.triplanarProjectionNifPaths.size(),
            config.triplanarProjectionTexturePaths.size(),
            config.triplanarProjectionIncludeSelected,
            config.tripleTapStochasticNifPaths.size(),
            config.tripleTapStochasticTexturePaths.size(),
            config.tripleTapStochasticIncludeSelected,
            config.atlasBakeResolution,
            config.atlasBakePaddingTexels,
            config.heightAtlasStorage,
            config.contentHash);
    }
    catch (const std::exception& e) {
        spdlog::warn("Object Reyes config '{}' is invalid JSON: {}", path->string(), e.what());
    }

    return config;
}

const ObjectReyesConfig& GetObjectReyesConfig()
{
    // Renderer configuration is process-lifetime state. Parsing and copying this
    // document for every parallel NIF cache probe adds avoidable filesystem, JSON,
    // and container work to scene startup.
    static const ObjectReyesConfig config = LoadObjectReyesConfig();
    return config;
}

bool ObjectReyesConfigMayAffectCachedPayload(const ObjectReyesConfig& config, const std::string& normalizedNifCacheKey)
{
    if (!config.loaded) {
        return false;
    }
    const std::string normalizedSlashKey = NormalizeObjectReyesNifWhitelistPath(normalizedNifCacheKey);
    const bool nifListed =
        config.nifPaths.contains(normalizedSlashKey) ||
        config.surfaceSamplingNifPaths.contains(normalizedSlashKey) ||
        config.bakedHeightNifPaths.contains(normalizedSlashKey) ||
        config.triplanarProjectionNifPaths.contains(normalizedSlashKey) ||
        config.tripleTapStochasticNifPaths.contains(normalizedSlashKey) ||
        std::any_of(
            config.bakedHeightMaterials.begin(),
            config.bakedHeightMaterials.end(),
            [&](const ObjectReyesConfig::BakedHeightMaterialEntry& entry) { return entry.nifPath == normalizedSlashKey; });
    if (config.surfaceSamplingMode == "atlasBakedHeight" || config.bakedHeightNifPaths.contains(normalizedSlashKey)) {
        return nifListed;
    }
    return config.nifPaths.contains(normalizedSlashKey) ||
        config.surfaceSamplingNifPaths.contains(normalizedSlashKey) ||
        config.bakedHeightNifPaths.contains(normalizedSlashKey) ||
        config.triplanarProjectionNifPaths.contains(normalizedSlashKey) ||
        config.tripleTapStochasticNifPaths.contains(normalizedSlashKey) ||
        std::any_of(
            config.bakedHeightMaterials.begin(),
            config.bakedHeightMaterials.end(),
            [&](const ObjectReyesConfig::BakedHeightMaterialEntry& entry) { return entry.nifPath == normalizedSlashKey; }) ||
        !config.texturePaths.empty() ||
        !config.surfaceSamplingTexturePaths.empty() ||
        !config.triplanarProjectionTexturePaths.empty() ||
        !config.tripleTapStochasticTexturePaths.empty() ||
        !config.displacementScaleOverrides.empty();
}

bool ObjectReyesConfigHasRuntimeAtlasForNif(const ObjectReyesConfig& config, const std::string& normalizedNifCacheKey)
{
    if (!config.loaded) {
        return false;
    }

    const std::string normalizedSlashKey = NormalizeObjectReyesNifWhitelistPath(normalizedNifCacheKey);
    const bool bakedHeightListed =
        config.bakedHeightNifPaths.contains(normalizedSlashKey) ||
        std::any_of(
            config.bakedHeightMaterials.begin(),
            config.bakedHeightMaterials.end(),
            [&](const ObjectReyesConfig::BakedHeightMaterialEntry& entry) { return entry.nifPath == normalizedSlashKey; });
    if (bakedHeightListed) {
        return true;
    }

    if (config.surfaceSamplingMode != "atlasBakedHeight") {
        return false;
    }

    return config.nifPaths.contains(normalizedSlashKey) ||
        config.surfaceSamplingNifPaths.contains(normalizedSlashKey) ||
        config.triplanarProjectionNifPaths.contains(normalizedSlashKey) ||
        config.tripleTapStochasticNifPaths.contains(normalizedSlashKey);
}

std::string ObjectReyesContentHashMarker(const ObjectReyesConfig& config)
{
    return "_object_reyes_" + std::string(kObjectReyesConfigVersion) + "_" + config.contentHash + "_texroots_";
}

std::string StableNifContentHashForObjectReyesAtlas(std::string_view contentHash)
{
    constexpr std::string_view marker = "_object_reyes_";
    const auto markerPos = contentHash.find(marker);
    if (markerPos != std::string_view::npos) {
        return std::string(contentHash.substr(0, markerPos));
    }
    return std::string(contentHash);
}

bool CachedContentHashMatchesObjectReyesConfig(const std::string& contentHash, const ObjectReyesConfig& config)
{
    if (!config.loaded) {
        return true;
    }

    const std::string marker = ObjectReyesContentHashMarker(config);
    return contentHash.find(marker) != std::string::npos;
}

std::string NifTreeWindContentHashMarker(const USDLoader::ImportSettings& settings)
{
	return "_nif_tree_wind_" + std::string(kNifTreeWindCacheVersion) +
		(settings.enableNifTreeProceduralWind ? "_1" : "_0");
}

bool CachedContentHashMatchesNifTreeWindSettings(
    const std::string& contentHash,
    const USDLoader::ImportSettings& settings)
{
    const auto marker = NifTreeWindContentHashMarker(settings);
    return contentHash.size() >= marker.size() &&
        contentHash.compare(contentHash.size() - marker.size(), marker.size(), marker) == 0;
}

std::string SanitizeFileStem(std::string_view value)
{
    std::string sanitized;
    sanitized.reserve(value.size());
    for (unsigned char ch : value) {
        if (std::isalnum(ch) || ch == '_' || ch == '-') {
            sanitized.push_back(static_cast<char>(ch));
        } else {
            sanitized.push_back('_');
        }
    }
    if (sanitized.empty()) {
        return "nif";
    }
    return sanitized;
}

std::string NifStemFromCacheKey(const std::string& normalizedCacheKey)
{
    fs::path path(s2ws(normalizedCacheKey));
    auto stem = ws2s(path.stem().wstring());
    return SanitizeFileStem(stem);
}

bool IsKnownNonRenderableNif(const std::string& normalizedCacheKey)
{
    fs::path path(s2ws(normalizedCacheKey));
    const std::string stem = ws2s(path.stem().wstring());
    const bool isCameraPath = normalizedCacheKey.starts_with("meshes\\cameras\\");
    const bool isEditorOrCollisionHelper =
        stem.find("trigger") != std::string::npos ||
        stem.find("extracollision") != std::string::npos;
    return stem == "skeleton" ||
        stem == "skeleton_female" ||
        stem == "skeletonbeast" ||
        stem == "skeletonbeast_female" ||
        stem == "camerashake" ||
        isCameraPath ||
        isEditorOrCollisionHelper;
}

std::string MakeStableSourceIdentifier(
    const std::string& normalizedCacheKey,
    const std::string& contentHash)
{
    std::string uriPath = normalizedCacheKey;
    std::replace(uriPath.begin(), uriPath.end(), '\\', '/');
    return "sarp-nif://" + uriPath + "#brnifly=" + contentHash;
}

std::string CacheContentFileKey(std::string_view contentHash)
{
    return Hex64(Fnv1a64(contentHash));
}

std::string MakeAssetFileName(const std::string& normalizedCacheKey, const std::string& pathHash, const std::string& contentHash)
{
    return NifStemFromCacheKey(normalizedCacheKey) + "__p" + pathHash + "__c" + CacheContentFileKey(contentHash) + std::string(kNifMetaCacheSuffix);
}

fs::path MakeObjectReyesRecipePayloadCachePath(const fs::path& finalizedCachePath)
{
    return finalizedCachePath.parent_path() / "object_reyes_recipe.payload";
}

bool HasAssetCacheSuffix(const fs::path& path)
{
    const auto fileName = org::PathText(path.filename());
    return fileName.size() >= kNifMetaCacheSuffix.size() &&
        fileName.ends_with(kNifMetaCacheSuffix);
}

std::string ExtractContentHashFromFileName(const fs::path& path)
{
    const auto fileName = org::PathText(path.filename());
    const auto marker = fileName.find("__c");
    if (marker == std::string::npos) {
        return {};
    }
    const auto begin = marker + 3;
    const auto end = fileName.find(std::string(kNifMetaCacheSuffix), begin);
    if (end == std::string::npos || end <= begin) {
        return {};
    }
    return fileName.substr(begin, end - begin);
}

std::string ExtractPathHashFromFileName(const fs::path& path)
{
    const auto fileName = org::PathText(path.filename());
    const auto pathMarker = fileName.find("__p");
    if (pathMarker == std::string::npos) {
        return {};
    }
    const auto begin = pathMarker + 3;
    const auto contentMarker = fileName.find("__c", begin);
    if (contentMarker == std::string::npos || contentMarker <= begin) {
        return {};
    }
    return fileName.substr(begin, contentMarker - begin);
}

fs::path CLodCacheRoot()
{
    return fs::path(GetCacheFilePath(L"", L"clod"));
}

fs::path AssetPathIndexRoot()
{
    return CLodCacheRoot() / "nif_meta_index";
}

fs::path AssetManifestPath()
{
    return AssetPathIndexRoot() / "manifest.tsv";
}

// Payloads retain the CLod assembly references created by USDLoader.  Bump this
// whenever that ownership/serialization contract changes so preprocessing
// cannot hide a stale inline-skeleton assembly behind an otherwise valid NIF
// payload cache.
// The version says when the format changes. A payload also stores the NIF converter's fingerprint
// (br::generated::kNifConverterFingerprint, cmake/SourceFingerprint.cmake): a hash of BRNifly, this file, the USD
// conversion and the serialized types. A payload written by other converter code is rejected and rebuilt, so a change that
// writes different values into the same format needs no bump here.
// 56: the import converter's fingerprint; every field of Material::ToCacheDescription (source fields, program textures, UV
// transform, the registered closure kind).
// 57 (OP11.2b): the material's source after its description (WriteMaterialSource: a Skyrim source's argument block, field by
// field), and OpenPBRMaterialParameters without its padding bytes (D111: payloads of one NIF are byte-identical between runs).
// 58 (OP11.4b): MaterialDescription::skyrimTextures (the NIF's soft-light map and environment mask) after the registered kind.
// 59 (OP11.5a): skyrimTextures' inner layer and back-light map (slots 6 and 7).
// 60 (OP11.5b): the source's argument block is version 5 (the Community Shaders PBR record).
// 61 (AP1): the material library's names are orgm_ (br_ before). A payload stores no library name, so its bytes are version
// 60's; the bump separates the caches made before the breaking API pass.
// 62: OpenPBRMaterialParameters::transmissionThickness; the source's argument block is version 6 (a Community Shaders record's
// subsurface).
// 63: which copy of the NIF the payload was made from (ImportedAssetPayload::cacheSourceVersion), after the content hash.
// 64: MaterialDescription::textureClampMode.
// 65: the parts' CLod metadata names the pages of schema 88.
constexpr std::uint32_t kPayloadCacheVersion = 65u;

enum class CachedSkeletonStorage : std::uint8_t
{
    None,
    SharedArtifact,
    Inline
};

struct AssetCacheIndex {
    std::shared_mutex mutex;
    std::once_flag manifestOnce;
    std::unordered_map<std::string, std::vector<fs::path>> byPathHash;
};

template <class T>
void HashPod(std::uint64_t& hash, const T& value)
{
    static_assert(std::is_trivially_copyable_v<T>);
    const auto* bytes = reinterpret_cast<const unsigned char*>(std::addressof(value));
    for (std::size_t i = 0; i < sizeof(T); ++i) {
        hash ^= bytes[i];
        hash *= 1099511628211ull;
    }
}

void HashString(std::uint64_t& hash, const std::string& value)
{
    const auto size = static_cast<std::uint64_t>(value.size());
    HashPod(hash, size);
    for (unsigned char ch : value) {
        hash ^= ch;
        hash *= 1099511628211ull;
    }
}

void HashChannels(std::uint64_t& hash, const std::vector<std::uint32_t>& channels)
{
    const auto size = static_cast<std::uint64_t>(channels.size());
    HashPod(hash, size);
    for (const auto channel : channels) {
        HashPod(hash, channel);
    }
}

void HashBinding(std::uint64_t& hash, const TextureAndConstant& binding)
{
    HashString(hash, binding.sourcePath);
    HashPod(hash, binding.factor.Get());
    HashChannels(hash, binding.channels);
    HashPod(hash, binding.uvSetIndex);
    HashString(hash, binding.uvSetName);
}

void HashOpenPBR(std::uint64_t& hash, const OpenPBRMaterialParameters& pbr)
{
    HashPod(hash, pbr.baseWeight);
    HashPod(hash, pbr.baseColor);
    HashPod(hash, pbr.baseDiffuseRoughness);
    HashPod(hash, pbr.baseMetalness);
    HashPod(hash, pbr.subsurfaceWeight);
    HashPod(hash, pbr.subsurfaceColor);
    HashPod(hash, pbr.subsurfaceRadius);
    HashPod(hash, pbr.subsurfaceRadiusScale);
    HashPod(hash, pbr.subsurfaceScatterAnisotropy);
    HashPod(hash, pbr.specularWeight);
    HashPod(hash, pbr.specularColor);
    HashPod(hash, pbr.specularRoughness);
    HashPod(hash, pbr.specularRoughnessAnisotropy);
    HashPod(hash, pbr.specularIor);
    HashPod(hash, pbr.specularAnisotropyRotationCosSin);
    HashPod(hash, pbr.coatWeight);
    HashPod(hash, pbr.coatColor);
    HashPod(hash, pbr.coatRoughness);
    HashPod(hash, pbr.coatRoughnessAnisotropy);
    HashPod(hash, pbr.coatIor);
    HashPod(hash, pbr.coatDarkening);
    HashPod(hash, pbr.coatAnisotropyRotationCosSin);
    HashPod(hash, pbr.fuzzWeight);
    HashPod(hash, pbr.fuzzColor);
    HashPod(hash, pbr.fuzzRoughness);
    HashPod(hash, pbr.transmissionWeight);
    HashPod(hash, pbr.transmissionColor);
    HashPod(hash, pbr.transmissionDepth);
    HashPod(hash, pbr.transmissionScatter);
    HashPod(hash, pbr.transmissionScatterAnisotropy);
    HashPod(hash, pbr.transmissionDispersionScale);
    HashPod(hash, pbr.transmissionDispersionAbbeNumber);
    HashPod(hash, pbr.transmissionThickness);
    HashPod(hash, pbr.thinFilmWeight);
    HashPod(hash, pbr.thinFilmThickness);
    HashPod(hash, pbr.thinFilmIor);
    HashPod(hash, pbr.emissionLuminance);
    HashPod(hash, pbr.emissionColor);
    HashPod(hash, pbr.geometryOpacity);
    HashPod(hash, pbr.geometryThinWalled);
}

std::uint64_t ComputeMaterialHash(const MaterialDescription& desc)
{
    std::uint64_t hash = 14695981039346656037ull;
    HashPod(hash, desc.materialModel);
    HashString(hash, desc.name);
    HashPod(hash, desc.diffuseColor);
    HashPod(hash, desc.emissiveColor);
    HashPod(hash, desc.alphaCutoff);
    HashPod(hash, desc.heightMapScale);
    HashPod(hash, desc.geometricDisplacementMin);
    HashPod(hash, desc.geometricDisplacementMax);
    HashPod(hash, desc.negateNormals);
    HashPod(hash, desc.invertNormalGreen);
    HashPod(hash, desc.forceDoubleSided);
    HashPod(hash, desc.enableGeometricDisplacement);
    HashPod(hash, desc.geometricDisplacementOptIn);
    HashPod(hash, desc.brniflyVertexAlpha);
    HashPod(hash, desc.brniflyZBufferWrite);
    HashPod(hash, desc.brniflyDecal);
    HashPod(hash, desc.brniflyDynamicDecal);
    HashPod(hash, desc.brniflyModelSpaceNormals);
    HashPod(hash, desc.heightMapFromBaseColorAlpha);
    HashPod(hash, desc.textureClampMode);
    HashPod(hash, desc.objectSurfaceSamplingMode);
    HashPod(hash, desc.objectSurfaceUseTriplanarProjection);
    HashPod(hash, desc.objectSurfaceUseTripleTapStochastic);
    HashPod(hash, desc.objectSurfaceTexelDensity);
    HashString(hash, desc.staticTextureOverrideSourceName);
    HashPod(hash, desc.blendState);
    HashBinding(hash, desc.baseColor);
    HashBinding(hash, desc.metallic);
    HashBinding(hash, desc.roughness);
    HashBinding(hash, desc.emissive);
    HashBinding(hash, desc.opacity);
    HashBinding(hash, desc.aoMap);
    HashBinding(hash, desc.heightMap);
    HashBinding(hash, desc.normal);
    HashOpenPBR(hash, desc.openPBR);
    HashPod(hash, desc.glintEnabled);
    HashPod(hash, desc.glint);
    HashBinding(hash, desc.openPBRTextures.coatColor);
    HashBinding(hash, desc.openPBRTextures.coatWeight);
    HashBinding(hash, desc.openPBRTextures.coatRoughness);
    HashBinding(hash, desc.openPBRTextures.fuzzColor);
    HashBinding(hash, desc.openPBRTextures.fuzzWeight);
    HashBinding(hash, desc.openPBRTextures.fuzzRoughness);
    // Hashed only when set, so identity-transform materials keep the hashes their caches were written with.
    if (!desc.uvTransform.IsIdentity()) {
        HashPod(hash, desc.uvTransform.offset);
        HashPod(hash, desc.uvTransform.scale);
        HashPod(hash, desc.uvTransform.rotation);
    }
    // Likewise: program textures and a registered closure kind count only when present.
    for (const MaterialAdditionalTexture& additional : desc.additionalTextures) {
        HashPod(hash, additional.role);
        HashPod(hash, additional.color);
        HashBinding(hash, additional.binding);
    }
    if (!desc.extensionKind.name.empty()) {
        HashString(hash, desc.extensionKind.name);
        for (const float parameter : desc.extensionKind.parameters) {
            HashPod(hash, parameter);
        }
    }
    // The Skyrim slots (OP11.4b), likewise only when bound.
    for (const TextureAndConstant* binding : { &desc.skyrimTextures.softLight, &desc.skyrimTextures.environmentMask,
             &desc.skyrimTextures.innerLayer, &desc.skyrimTextures.backlight }) {
        if (binding->texture || !binding->sourcePath.empty()) {
            HashBinding(hash, *binding);
        }
    }
    return hash;
}

std::uint64_t ComputeMaterialHash(const Material& material)
{
    return ComputeMaterialHash(material.ToCacheDescription());
}

void EnsurePayloadMaterialHashes(USDLoader::ImportedAssetPayload& payload)
{
    if (payload.meshMaterialHashes.size() == payload.meshes.size()) {
        return;
    }

    payload.meshMaterialHashes.clear();
    payload.meshMaterialHashes.reserve(payload.meshes.size());
    for (const auto& mesh : payload.meshes) {
        if (!mesh || !mesh->material) {
            payload.meshMaterialHashes.push_back(0);
            continue;
        }
        payload.meshMaterialHashes.push_back(ComputeMaterialHash(*mesh->material));
    }
}

AssetCacheIndex& GetAssetCacheIndex()
{
    static AssetCacheIndex index;
    return index;
}

void SortNewestFirst(std::vector<fs::path>& paths)
{
    std::sort(paths.begin(), paths.end(), [](const fs::path& lhs, const fs::path& rhs) {
        std::error_code lhsEc;
        std::error_code rhsEc;
        const auto lhsTime = fs::last_write_time(lhs, lhsEc);
        const auto rhsTime = fs::last_write_time(rhs, rhsEc);
        if (lhsEc || rhsEc || lhsTime == rhsTime) {
            return lhs.native() > rhs.native();
        }
        return lhsTime > rhsTime;
    });
}

void StoreAssetManifest(const std::unordered_map<std::string, std::vector<fs::path>>& byPathHash)
{
    const fs::path manifestPath = AssetManifestPath();
    std::error_code ec;
    fs::create_directories(manifestPath.parent_path(), ec);
    if (ec) {
        return;
    }

    fs::path tempPath = manifestPath;
    tempPath += ".tmp";
    {
        std::ofstream out(tempPath, std::ios::binary | std::ios::trunc);
        if (!out) {
            return;
        }

        for (const auto& [pathHash, paths] : byPathHash) {
            for (const auto& path : paths) {
                out << pathHash << '\t' << org::PathText(path) << '\n';
            }
        }
    }

    fs::rename(tempPath, manifestPath, ec);
    if (ec) {
        fs::remove(manifestPath, ec);
        ec.clear();
        fs::rename(tempPath, manifestPath, ec);
    }
}

void LoadAssetManifestLocked(AssetCacheIndex& index)
{
    std::unordered_map<std::string, std::vector<fs::path>> loaded;
    const fs::path manifestPath = AssetManifestPath();
    std::ifstream manifest(manifestPath, std::ios::binary);
    if (manifest) {
        std::string line;
        while (std::getline(manifest, line)) {
            if (line.empty()) {
                continue;
            }

            const auto tab = line.find('\t');
            if (tab == std::string::npos || tab == 0 || tab + 1 >= line.size()) {
                continue;
            }

            std::string pathHash = line.substr(0, tab);
            fs::path path;
            try {
                path = org::PathFromText(std::string_view(line).substr(tab + 1));
            }
            catch (const std::system_error&) {
                continue; // Not UTF-8: not a path StoreAssetManifest wrote.
            }
            if (!pathHash.empty() &&
                HasAssetCacheSuffix(path) &&
                ExtractPathHashFromFileName(path) == pathHash) {
                loaded[std::move(pathHash)].push_back(std::move(path));
            }
        }
    }

    index.byPathHash = std::move(loaded);
}

void EnsureAssetManifestLoaded(AssetCacheIndex& index)
{
    std::call_once(index.manifestOnce, [&index]() { LoadAssetManifestLocked(index); });
}

std::vector<fs::path> FindCachedAssets(const std::string& pathHash)
{
    auto& index = GetAssetCacheIndex();
    EnsureAssetManifestLoaded(index);
    {
        std::shared_lock lock(index.mutex);
        auto it = index.byPathHash.find(pathHash);
        if (it != index.byPathHash.end()) {
            return it->second;
        }
    }
    return {};
}

void RegisterCachedAsset(const std::string& pathHash, const fs::path& cachePath)
{
    if (pathHash.empty() || cachePath.empty()) {
        return;
    }

    auto& index = GetAssetCacheIndex();
    EnsureAssetManifestLoaded(index);
    std::unique_lock lock(index.mutex);
    auto& paths = index.byPathHash[pathHash];
    if (std::find(paths.begin(), paths.end(), cachePath) == paths.end()) {
        paths.push_back(cachePath);
        SortNewestFirst(paths);
        StoreAssetManifest(index.byPathHash);
    }
}

USDLoader::InMemoryStageOptions MakeStageOptions(
    const std::string& sourceIdentifier,
    const std::string& sourceDirectory,
    const std::vector<std::string>& textureSearchRoots,
    const std::string& layerIdentifierHint,
    const ObjectReyesConfig& objectReyesConfig,
    const std::string& normalizedCacheKey)
{
    USDLoader::InMemoryStageOptions options{};
    options.readCachedMeshGeometry = true;
    // Plain meshes, whoever imports: merged static meshes open them as parts, which an assembly cannot be.
    options.allowWholeAssetAssembly = false;
    options.sourceIdentifier = sourceIdentifier;
    options.sourceDirectory = sourceDirectory;
    options.textureSearchRoots = textureSearchRoots;
    options.layerIdentifierHint = layerIdentifierHint;
    options.objectReyesNifPath = NormalizeObjectReyesNifWhitelistPath(normalizedCacheKey);
    options.objectReyesConfigHash = objectReyesConfig.contentHash;
    options.objectReyesTexturePaths.assign(
        objectReyesConfig.texturePaths.begin(),
        objectReyesConfig.texturePaths.end());
    std::sort(options.objectReyesTexturePaths.begin(), options.objectReyesTexturePaths.end());
    options.objectReyesSurfaceSamplingTexturePaths.assign(
        objectReyesConfig.surfaceSamplingTexturePaths.begin(),
        objectReyesConfig.surfaceSamplingTexturePaths.end());
    std::sort(options.objectReyesSurfaceSamplingTexturePaths.begin(), options.objectReyesSurfaceSamplingTexturePaths.end());
    options.objectReyesTriplanarProjectionTexturePaths.assign(
        objectReyesConfig.triplanarProjectionTexturePaths.begin(),
        objectReyesConfig.triplanarProjectionTexturePaths.end());
    std::sort(options.objectReyesTriplanarProjectionTexturePaths.begin(), options.objectReyesTriplanarProjectionTexturePaths.end());
    options.objectReyesTripleTapStochasticTexturePaths.assign(
        objectReyesConfig.tripleTapStochasticTexturePaths.begin(),
        objectReyesConfig.tripleTapStochasticTexturePaths.end());
    std::sort(options.objectReyesTripleTapStochasticTexturePaths.begin(), options.objectReyesTripleTapStochasticTexturePaths.end());
    options.objectReyesDisplacementScaleOverrides = objectReyesConfig.displacementScaleOverrides;
    options.objectReyesNifMatched =
        objectReyesConfig.loaded &&
        objectReyesConfig.nifPaths.contains(options.objectReyesNifPath);
    const bool bakedHeightNifMatched =
        objectReyesConfig.loaded &&
        objectReyesConfig.bakedHeightNifPaths.contains(options.objectReyesNifPath);
    options.objectReyesSurfaceSamplingEnabled =
        objectReyesConfig.loaded &&
        (bakedHeightNifMatched ||
         objectReyesConfig.surfaceSamplingMode == "triplanarStochastic" ||
         objectReyesConfig.surfaceSamplingMode == "atlasBakedHeight");
    if (bakedHeightNifMatched || objectReyesConfig.surfaceSamplingMode == "atlasBakedHeight") {
        options.objectReyesSurfaceSamplingMode = ObjectSurfaceSamplingMode::AtlasBakedHeight;
    }
    else if (objectReyesConfig.surfaceSamplingMode == "triplanarStochastic") {
        options.objectReyesSurfaceSamplingMode = ObjectSurfaceSamplingMode::TriplanarStochastic;
    }
    else {
        options.objectReyesSurfaceSamplingMode = ObjectSurfaceSamplingMode::None;
    }
    options.objectReyesSurfaceSamplingIncludeSelected = objectReyesConfig.surfaceSamplingIncludeSelected;
    options.objectReyesSurfaceSamplingNifMatched =
        options.objectReyesSurfaceSamplingEnabled &&
        (bakedHeightNifMatched || objectReyesConfig.surfaceSamplingNifPaths.contains(options.objectReyesNifPath));
    options.objectReyesTriplanarProjectionIncludeSelected = objectReyesConfig.triplanarProjectionIncludeSelected;
    options.objectReyesTriplanarProjectionNifMatched =
        objectReyesConfig.triplanarProjectionNifPaths.contains(options.objectReyesNifPath);
    options.objectReyesTripleTapStochasticIncludeSelected = objectReyesConfig.tripleTapStochasticIncludeSelected;
    options.objectReyesTripleTapStochasticNifMatched =
        objectReyesConfig.tripleTapStochasticNifPaths.contains(options.objectReyesNifPath);
    options.objectReyesAtlasBakeResolution = objectReyesConfig.atlasBakeResolution;
    options.objectReyesAtlasBakePaddingTexels = objectReyesConfig.atlasBakePaddingTexels;
    options.objectReyesHeightAtlasStorage = objectReyesConfig.heightAtlasStorage;
    options.objectReyesBakedHeightMaterials.reserve(objectReyesConfig.bakedHeightMaterials.size());
    for (const auto& entry : objectReyesConfig.bakedHeightMaterials) {
        options.objectReyesBakedHeightMaterials.push_back(USDLoader::ObjectReyesBakedHeightMaterialEntry{
            .nifPath = entry.nifPath,
            .materialTexturePaths = entry.materialTexturePaths
        });
    }
    options.isUsdPackage = false;
    return options;
}

class BinaryWriter
{
public:
    explicit BinaryWriter(const fs::path& path) : file(path, std::ios::binary | std::ios::trunc), out(file) {}
    explicit BinaryWriter(std::ostream& stream) : out(stream) {}
    explicit operator bool() const { return static_cast<bool>(out); }

    template <class T>
    void Pod(const T& value)
    {
        out.write(reinterpret_cast<const char*>(std::addressof(value)), sizeof(T));
    }

    void Bytes(const void* data, std::uint64_t size)
    {
        if (size != 0) {
            out.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
        }
    }

    void String(const std::string& value)
    {
        const std::uint64_t size = value.size();
        Pod(size);
        Bytes(value.data(), size);
    }

    void WString(const std::wstring& value)
    {
        const std::uint64_t size = value.size();
        Pod(size);
        Bytes(value.data(), size * sizeof(wchar_t));
    }

    template <class T>
    void PodVector(const std::vector<T>& values)
    {
        const std::uint64_t size = values.size();
        Pod(size);
        Bytes(values.data(), size * sizeof(T));
    }

    bool Good() const { return static_cast<bool>(out); }
	bool Close()
	{
		out.flush();
		const bool good = static_cast<bool>(out);
		file.close();
		return good;
	}

private:
    std::ofstream file;
    std::ostream& out;
};

// A read-only view of one cache file. The file and mapping handles are closed once the view exists (the view
// keeps the section alive), so a retained view costs address space and no handles.
struct MappedCacheFile
{
    const std::uint8_t* bytes{ nullptr };
    std::size_t size{ 0 };

    MappedCacheFile() = default;
    MappedCacheFile(const MappedCacheFile&) = delete;
    MappedCacheFile& operator=(const MappedCacheFile&) = delete;
    ~MappedCacheFile()
    {
        if (bytes) UnmapViewOfFile(bytes);
    }

    static std::shared_ptr<const MappedCacheFile> Open(const fs::path& path)
    {
        BT_ZONE_SCOPE("NifLoader::MappedCacheFile::Open");
        const HANDLE file = CreateFileW(
            path.c_str(),
            GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_RANDOM_ACCESS,
            nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            return nullptr;
        }
        auto mapped = std::make_shared<MappedCacheFile>();
        LARGE_INTEGER fileSize{};
        if (!GetFileSizeEx(file, std::addressof(fileSize)) ||
            fileSize.QuadPart < 0 ||
            static_cast<std::uint64_t>(fileSize.QuadPart) > 512ull * 1024ull * 1024ull) {
            CloseHandle(file);
            return nullptr;
        }
        mapped->size = static_cast<std::size_t>(fileSize.QuadPart);
        if (mapped->size != 0) {
            const HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
            if (mapping) {
                mapped->bytes = static_cast<const std::uint8_t*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0));
                CloseHandle(mapping);
            }
        }
        CloseHandle(file);
        if (mapped->size != 0 && !mapped->bytes) {
            return nullptr;
        }
        return mapped;
    }
};

// Payload cache files kept mapped for later readers in the same process (SetRetainCachedPayloadFiles): the offline
// preprocessor's mesh stage opens every payload, and its recipe and micromap stages load the same payloads again.
// Under MO2 each open waits on the VFS lock; a retained view is read from memory instead. Every reader still parses
// the bytes with its own import settings. A write or removal of a path drops its view first.
class RetainedCacheFiles
{
public:
    std::shared_ptr<const MappedCacheFile> Open(const fs::path& path)
    {
        if (!enabled.load(std::memory_order_acquire)) {
            return MappedCacheFile::Open(path);
        }
        auto& shard = ShardFor(path);
        {
            std::lock_guard lock(shard.mutex);
            if (const auto found = shard.views.find(path.native()); found != shard.views.end()) {
                return found->second;
            }
        }
        auto opened = MappedCacheFile::Open(path);
        if (!opened || !enabled.load(std::memory_order_acquire)) {
            return opened;
        }
        std::lock_guard lock(shard.mutex);
        return shard.views.try_emplace(path.native(), std::move(opened)).first->second;
    }

    void Forget(const fs::path& path)
    {
        auto& shard = ShardFor(path);
        std::lock_guard lock(shard.mutex);
        shard.views.erase(path.native());
    }

    void SetEnabled(bool value)
    {
        enabled.store(value, std::memory_order_release);
        if (!value) {
            for (auto& shard : shards) {
                std::lock_guard lock(shard.mutex);
                shard.views.clear();
            }
        }
    }

private:
    struct Shard
    {
        std::mutex mutex;
        std::unordered_map<std::wstring, std::shared_ptr<const MappedCacheFile>> views;
    };

    Shard& ShardFor(const fs::path& path)
    {
        return shards[std::hash<std::wstring>{}(path.native()) % shards.size()];
    }

    std::atomic<bool> enabled{ false };
    std::array<Shard, 64> shards;
};

RetainedCacheFiles& GetRetainedCacheFiles()
{
    // Never destroyed: views still retained at exit go with the address space, which is far cheaper than unmapping
    // thousands of them one at a time (about 0.5 s for the preprocessor's ~9500 payloads).
    static RetainedCacheFiles* const retained = new RetainedCacheFiles;
    return *retained;
}

class BinaryReader
{
public:
    explicit BinaryReader(const fs::path& path)
    {
        BT_ZONE_SCOPE("NifLoader::BinaryReader::OpenMappedFile");
        if (org::clod::CachePack::Entry packed{}; org::clod::CachePack::Find(path, packed) && packed.size <= 512ull * 1024ull * 1024ull) {
            bytes = reinterpret_cast<const std::uint8_t*>(packed.data);
            size = static_cast<std::size_t>(packed.size);
            valid = true;
            return;
        }
        mapped = GetRetainedCacheFiles().Open(path);
        if (!mapped) {
            return;
        }
        bytes = mapped->bytes;
        size = mapped->size;
        valid = true;
    }

    // The bytes must outlive the reader.
    explicit BinaryReader(std::span<const std::byte> from) :
        bytes(reinterpret_cast<const std::uint8_t*>(from.data())), size(from.size()), valid(true) {}

    BinaryReader(const BinaryReader&) = delete;
    BinaryReader& operator=(const BinaryReader&) = delete;

    explicit operator bool() const { return valid; }
    bool AtEnd() const { return offset == size; }

    template <class T>
    bool Pod(T& value)
    {
        if (offset > size || size - offset < sizeof(T)) {
            return false;
        }
        std::memcpy(std::addressof(value), bytes + offset, sizeof(T));
        offset += sizeof(T);
        return true;
    }

    bool Bytes(void* data, std::uint64_t size)
    {
        if (size == 0) {
            return true;
        }
        if (offset > this->size || this->size - offset < size) {
            return false;
        }
        std::memcpy(data, bytes + offset, static_cast<std::size_t>(size));
        offset += static_cast<std::size_t>(size);
        return true;
    }

    // Reads a count of values that take at least leastBytes each. One the rest of the file cannot hold is damage, and is refused
    // before anything is sized by it.
    bool Count(std::uint64_t& count, std::uint64_t largest, std::uint64_t leastBytes)
    {
        return Pod(count) && count <= largest && count <= (size - offset) / leastBytes;
    }

    bool String(std::string& value)
    {
        std::uint64_t size = 0;
        if (!Count(size, 64ull * 1024ull * 1024ull, 1u)) {
            return false;
        }
        value.resize(static_cast<std::size_t>(size));
        return Bytes(value.data(), size);
    }

    bool WString(std::wstring& value)
    {
        std::uint64_t size = 0;
        if (!Count(size, 64ull * 1024ull * 1024ull / sizeof(wchar_t), sizeof(wchar_t))) {
            return false;
        }
        value.resize(static_cast<std::size_t>(size));
        return Bytes(value.data(), size * sizeof(wchar_t));
    }

    template <class T>
    bool PodVector(std::vector<T>& values)
    {
        std::uint64_t size = 0;
        if (!Count(size, 256ull * 1024ull * 1024ull / sizeof(T), sizeof(T))) {
            return false;
        }
        values.resize(static_cast<std::size_t>(size));
        return Bytes(values.data(), size * sizeof(T));
    }

    // Skips what PodVector would read, without touching its pages.
    template <class T>
    bool SkipPodVector(std::uint64_t& count)
    {
        if (!Count(count, 256ull * 1024ull * 1024ull / sizeof(T), sizeof(T))) {
            return false;
        }
        offset += static_cast<std::size_t>(count * sizeof(T));
        return true;
    }

private:
    std::shared_ptr<const MappedCacheFile> mapped;
    const std::uint8_t* bytes{ nullptr };
    std::size_t size{ 0 };
    std::size_t offset{ 0 };
    bool valid{ false };
};

void WriteMatrix(BinaryWriter& writer, const DirectX::XMMATRIX& matrix)
{
    DirectX::XMFLOAT4X4 stored{};
    DirectX::XMStoreFloat4x4(std::addressof(stored), matrix);
    writer.Pod(stored);
}

bool ReadMatrix(BinaryReader& reader, DirectX::XMMATRIX& matrix)
{
    DirectX::XMFLOAT4X4 stored{};
    if (!reader.Pod(stored)) {
        return false;
    }
    matrix = DirectX::XMLoadFloat4x4(std::addressof(stored));
    return true;
}

void WriteStringVector(BinaryWriter& writer, std::span<const std::string> values)
{
    const std::uint64_t size = values.size();
    writer.Pod(size);
    for (const auto& value : values) {
        writer.String(value);
    }
}

bool ReadStringVector(BinaryReader& reader, std::vector<std::string>& values)
{
    std::uint64_t size = 0;
    if (!reader.Count(size, 100000u, sizeof(std::uint64_t))) {
        return false;
    }
    values.resize(static_cast<std::size_t>(size));
    for (auto& value : values) {
        if (!reader.String(value)) {
            return false;
        }
    }
    return true;
}

void WritePrototypeGeometry(BinaryWriter& writer, const br::import::RenderablePrototypeGeometry& geometry)
{
    writer.Pod(geometry.vertexFlags);
    writer.PodVector(geometry.vertices);
    writer.PodVector(geometry.indices);
}

bool ReadPrototypeGeometry(BinaryReader& reader, br::import::RenderablePrototypeGeometry& geometry, bool load)
{
    if (!load) {
        std::uint64_t vertexCount = 0;
        std::uint64_t indexCount = 0;
        return reader.Pod(geometry.vertexFlags) &&
            reader.SkipPodVector<decltype(geometry.vertices)::value_type>(vertexCount) &&
            reader.SkipPodVector<decltype(geometry.indices)::value_type>(indexCount) &&
            vertexCount <= 10000000u && indexCount <= 30000000u;
    }
    if (!reader.Pod(geometry.vertexFlags) ||
        !reader.PodVector(geometry.vertices) ||
        !reader.PodVector(geometry.indices)) {
        return false;
    }
    return geometry.vertices.size() <= 10000000u && geometry.indices.size() <= 30000000u;
}

void WritePrototypeGeometryVector(
    BinaryWriter& writer,
    const std::vector<br::import::RenderablePrototypeGeometry>& geometries)
{
    const std::uint64_t size = geometries.size();
    writer.Pod(size);
    for (const auto& geometry : geometries) {
        WritePrototypeGeometry(writer, geometry);
    }
}

bool ReadPrototypeGeometryVector(
    BinaryReader& reader,
    std::vector<br::import::RenderablePrototypeGeometry>& geometries,
    bool load)
{
    std::uint64_t size = 0;
    if (!reader.Count(size, 100000u, sizeof(std::uint32_t) + 2u * sizeof(std::uint64_t))) {
        return false;
    }
    geometries.resize(static_cast<std::size_t>(size));
    for (auto& geometry : geometries) {
        if (!ReadPrototypeGeometry(reader, geometry, load)) {
            return false;
        }
    }
    return true;
}

std::string BuildCachedTextureSourceIdentity(
    const std::string& texturePath,
    TextureSemantic semantic,
    bool preferSRGB,
    NormalMapConvention normalConvention)
{
    return texturePath + "|semantic:" + std::to_string(static_cast<std::uint32_t>(semantic)) +
        (preferSRGB ? "|srgb" : "|linear") +
        "|normalconv:" + std::to_string(static_cast<std::uint32_t>(normalConvention));
}

TextureProcessingSettings MakeCachedTextureProcessingSettings(
    const std::string& texturePath,
    TextureSemantic semantic,
    bool preferSRGB,
    NormalMapConvention normalConvention)
{
    return MakeMaterialTextureProcessingSettings(
        semantic,
        preferSRGB,
        BuildCachedTextureSourceIdentity(texturePath, semantic, preferSRGB, normalConvention),
        false,
        normalConvention);
}

TextureProcessingSettings GetTextureBindingProcessingSettings(
    const TextureAndConstant& binding,
    TextureSemantic semantic,
    bool preferSRGB,
    NormalMapConvention normalConvention,
    const std::string& texturePath)
{
    if (binding.texture) {
        const TextureProcessingSettings& settings = binding.texture->ProcessingSettings();
        if (settings.isParticipatingMaterialTexture || settings.semantic != TextureSemantic::Unknown) {
            return settings;
        }
    }
    return MakeCachedTextureProcessingSettings(texturePath, semantic, preferSRGB, normalConvention);
}

std::string NormalizeTextureRelativePath(std::string path)
{
    for (char& ch : path) {
        if (ch == '/') {
            ch = '\\';
        }
    }
    while (!path.empty() && (path.front() == '\\' || path.front() == '/')) {
        path.erase(path.begin());
    }
    return path;
}

std::atomic<bool> g_memoizeCachedTexturePaths{ false };

std::optional<fs::path> ResolveCachedTexturePathUncached(
    const std::string& texturePath,
    const std::vector<std::string>& textureSearchRoots);

// A cached payload stores its texture paths relative to the search roots it was imported with (Data and every
// loose mod root), so each binding probes every root on disk; under MO2 each probe waits on the VFS lock. With
// memoization on (the offline preprocessor, whose file tree is fixed for the run) each path/roots pair is
// probed once per process.
std::optional<fs::path> ResolveCachedTexturePath(
    const std::string& texturePath,
    const std::vector<std::string>& textureSearchRoots)
{
    if (!g_memoizeCachedTexturePaths.load(std::memory_order_relaxed)) {
        return ResolveCachedTexturePathUncached(texturePath, textureSearchRoots);
    }
    struct Shard {
        std::shared_mutex mutex;
        std::unordered_map<std::string, std::optional<fs::path>> results;
    };
    static std::array<Shard, 64> shards;
    std::string key = texturePath;
    for (const auto& root : textureSearchRoots) {
        key.push_back('\0');
        key.append(root);
    }
    auto& shard = shards[std::hash<std::string>{}(key) % shards.size()];
    {
        std::shared_lock lock(shard.mutex);
        if (const auto found = shard.results.find(key); found != shard.results.end()) return found->second;
    }
    auto resolved = ResolveCachedTexturePathUncached(texturePath, textureSearchRoots);
    std::unique_lock lock(shard.mutex);
    shard.results.try_emplace(std::move(key), resolved);
    return resolved;
}

// With memoization on, file existence and canonical forms are remembered per candidate path: the same texture is
// probed under the same Data and mod roots for every model that uses it. Keys are 64-bit path hashes.
bool IsRegularFileForCachedTexture(const fs::path& candidate)
{
    if (!g_memoizeCachedTexturePaths.load(std::memory_order_relaxed)) {
        std::error_code ec;
        return fs::is_regular_file(candidate, ec);
    }
    struct Shard {
        std::shared_mutex mutex;
        std::unordered_map<std::size_t, bool> exists;
    };
    static std::array<Shard, 64> shards;
    const auto key = std::hash<std::wstring>{}(candidate.native());
    auto& shard = shards[key % shards.size()];
    {
        std::shared_lock lock(shard.mutex);
        if (const auto found = shard.exists.find(key); found != shard.exists.end()) return found->second;
    }
    std::error_code ec;
    const bool exists = fs::is_regular_file(candidate, ec);
    std::unique_lock lock(shard.mutex);
    shard.exists.try_emplace(key, exists);
    return exists;
}

fs::path CanonicalCachedTexturePath(const fs::path& candidate)
{
    const auto canonicalize = [&] {
        std::error_code ec;
        fs::path resolved = fs::weakly_canonical(candidate, ec);
        return ec ? candidate : resolved;
    };
    if (!g_memoizeCachedTexturePaths.load(std::memory_order_relaxed)) return canonicalize();
    struct Shard {
        std::shared_mutex mutex;
        std::unordered_map<std::wstring, fs::path> canonical;
    };
    static std::array<Shard, 64> shards;
    auto& shard = shards[std::hash<std::wstring>{}(candidate.native()) % shards.size()];
    {
        std::shared_lock lock(shard.mutex);
        if (const auto found = shard.canonical.find(candidate.native()); found != shard.canonical.end()) return found->second;
    }
    auto resolved = canonicalize();
    std::unique_lock lock(shard.mutex);
    shard.canonical.try_emplace(candidate.native(), resolved);
    return resolved;
}

// The roots every lookup appends: the working directory and SARP's resource caches. Fixed for the process when
// memoizing; otherwise read per lookup, as before.
std::vector<fs::path> FallbackTextureRoots()
{
    std::vector<fs::path> roots;
    std::error_code ec;
    roots.emplace_back(fs::current_path(ec));
    char* tempEnv = nullptr;
    std::size_t tempEnvLength = 0;
    if (_dupenv_s(&tempEnv, &tempEnvLength, "LOCALAPPDATA") == 0 && tempEnv && *tempEnv) {
        roots.emplace_back(fs::path(tempEnv) / "Temp" / "SARP" / "ResourceCache");
    }
    std::free(tempEnv);
    roots.emplace_back(fs::temp_directory_path(ec) / "SARP" / "ResourceCache");
    return roots;
}

std::optional<fs::path> ResolveCachedTexturePathUncached(
    const std::string& texturePath,
    const std::vector<std::string>& textureSearchRoots)
{
    if (texturePath.empty()) {
        return std::nullopt;
    }

    std::error_code ec;
    const fs::path input(texturePath);
    if (IsRegularFileForCachedTexture(input)) {
        return CanonicalCachedTexturePath(input);
    }

    const std::string normalizedRelative = NormalizeTextureRelativePath(texturePath);
    std::string withoutTexturesPrefix = normalizedRelative;
    std::string lower = normalizedRelative;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    if (lower.rfind("textures\\", 0) == 0) {
        withoutTexturesPrefix = normalizedRelative.substr(std::string_view("textures\\").size());
    }

    std::vector<fs::path> candidateRoots;
    for (const std::string& root : textureSearchRoots) {
        if (!root.empty()) {
            candidateRoots.emplace_back(root);
        }
    }

    if (g_memoizeCachedTexturePaths.load(std::memory_order_relaxed)) {
        static const std::vector<fs::path> fallback = FallbackTextureRoots();
        candidateRoots.insert(candidateRoots.end(), fallback.begin(), fallback.end());
    } else {
        const auto fallback = FallbackTextureRoots();
        candidateRoots.insert(candidateRoots.end(), fallback.begin(), fallback.end());
    }

    for (const fs::path& root : candidateRoots) {
        std::array<fs::path, 2> candidates = {
            root / normalizedRelative,
            root / "textures" / withoutTexturesPrefix
        };
        for (const fs::path& candidate : candidates) {
            if (IsRegularFileForCachedTexture(candidate)) {
                return CanonicalCachedTexturePath(candidate);
            }
        }
    }

    return std::nullopt;
}

void WriteTextureProcessingSettings(BinaryWriter& writer, const TextureProcessingSettings& settings)
{
    writer.Pod(static_cast<std::uint32_t>(settings.semantic));
    writer.Pod(settings.isParticipatingMaterialTexture);
    writer.Pod(settings.requestMipChain);
    writer.Pod(settings.requestBlockCompression);
    writer.Pod(settings.allowAsyncPlaceholder);
    writer.Pod(settings.allowCpuBootstrapBeforeAsyncProcessing);
    writer.Pod(settings.preferSRGB);
    writer.Pod(settings.preservePackedChannels);
    writer.Pod(static_cast<std::uint32_t>(settings.normalConvention));
    writer.String(settings.sourceIdentity);
}

bool ReadTextureProcessingSettings(BinaryReader& reader, TextureProcessingSettings& settings)
{
    std::uint32_t semantic = 0;
    std::uint32_t normalConvention = 0;
    if (!reader.Pod(semantic) ||
        !reader.Pod(settings.isParticipatingMaterialTexture) ||
        !reader.Pod(settings.requestMipChain) ||
        !reader.Pod(settings.requestBlockCompression) ||
        !reader.Pod(settings.allowAsyncPlaceholder) ||
        !reader.Pod(settings.allowCpuBootstrapBeforeAsyncProcessing) ||
        !reader.Pod(settings.preferSRGB) ||
        !reader.Pod(settings.preservePackedChannels) ||
        !reader.Pod(normalConvention) ||
        !reader.String(settings.sourceIdentity)) {
        return false;
    }
    settings.semantic = static_cast<TextureSemantic>(semantic);
    settings.normalConvention = static_cast<NormalMapConvention>(normalConvention);
    return true;
}

bool NormalTextureNeedsReconstructedZ(rhi::Format format)
{
    switch (format) {
    case rhi::Format::BC5_UNorm:
    case rhi::Format::BC5_SNorm:
    case rhi::Format::R8G8_UNorm:
    case rhi::Format::R8G8_SNorm:
        return true;
    default:
        return false;
    }
}

void WriteTextureBinding(
    BinaryWriter& writer,
    const TextureAndConstant& binding,
    TextureSemantic semantic,
    bool preferSRGB,
    NormalMapConvention normalConvention = NormalMapConvention::DirectX)
{
    const std::string texturePath = !binding.sourcePath.empty()
        ? binding.sourcePath
        : (binding.texture ? binding.texture->Meta().filePath : std::string{});
    writer.Pod(binding.texture != nullptr || !texturePath.empty());
    writer.String(texturePath);
    writer.Pod(binding.factor.Get());
    writer.Pod(binding.uvSetIndex);
    writer.String(binding.uvSetName);
    writer.PodVector(binding.channels);
    WriteTextureProcessingSettings(
        writer,
        GetTextureBindingProcessingSettings(binding, semantic, preferSRGB, normalConvention, texturePath));
}

bool ReadTextureBinding(
    BinaryReader& reader,
    TextureAndConstant& binding,
    TextureSemantic semantic,
    bool preferSRGB,
    const std::vector<std::string>& textureSearchRoots,
    bool loadMaterialTextures,
    std::uint8_t textureClampMode,
    std::uint8_t alphaCoverageReference = 0)
{
    ZoneScopedN("NifLoader::ReadTextureBinding");
    bool hadTexture = false;
    std::string texturePath;
    float factor = 1.0f;
    if (!reader.Pod(hadTexture) || !reader.String(texturePath) || !reader.Pod(factor) || !reader.Pod(binding.uvSetIndex) || !reader.String(binding.uvSetName) || !reader.PodVector(binding.channels)) {
        return false;
    }
    TextureProcessingSettings processing{};
    if (!ReadTextureProcessingSettings(reader, processing)) {
        return false;
    }
    if (processing.semantic == TextureSemantic::Unknown && !texturePath.empty()) {
        processing = MakeCachedTextureProcessingSettings(
            texturePath,
            TextureSemantic::Unknown,
            preferSRGB,
            NormalMapConvention::DirectX);
    }
    binding.factor = factor;
    binding.sourcePath = texturePath;
    if (!texturePath.empty()) {
        ZoneText(texturePath.data(), texturePath.size());
    }
    if (!hadTexture || !loadMaterialTextures) {
        return true;
    }

    std::optional<fs::path> resolvedTexturePath;
    {
        ZoneScopedN("NifLoader::ReadTextureBinding::ResolveCachedTexturePath");
        resolvedTexturePath = ResolveCachedTexturePath(texturePath, textureSearchRoots);
    }
    if (resolvedTexturePath) {
        try {
            br::textures::TextureRequest request;
            request.source = br::textures::MakeFileTextureSource(*resolvedTexturePath);
            request.processing = processing;
            request.processing.keepNormalAlpha = semantic == TextureSemantic::Normal; // a Skyrim normal map's alpha is its specular mask
            request.processing.alphaCoverageReference = alphaCoverageReference;
            request.preferSRGB = processing.isParticipatingMaterialTexture ? processing.preferSRGB : preferSRGB;
            request.sampler = TextureClampModeSampler(textureClampMode);
            request.debugName = texturePath;
            binding.texture = br::textures::RequestTexture(std::move(request));
            if (binding.texture) {
                if (semantic == TextureSemantic::Normal &&
                    NormalTextureNeedsReconstructedZ(binding.texture->Format())) {
                    binding.channels = { 0u, 1u, 4u };
                }
            }
        } catch (const std::exception& ex) {
            spdlog::warn("nif_asset_payload_cache: failed to reload texture '{}': {}", texturePath, ex.what());
            binding.texture.reset();
        }
    }
    return true;
}

// OpenPBRMaterialParameters is floats up to its trailing bool (no padding inside it), then the bool: written without the padding
// after it, which is uninitialised (D111), so equal parameters write equal bytes.
constexpr std::size_t kOpenPBRParameterFloatBytes = offsetof(OpenPBRMaterialParameters, geometryThinWalled);
static_assert(kOpenPBRParameterFloatBytes % sizeof(float) == 0u && kOpenPBRParameterFloatBytes + sizeof(bool) <= sizeof(OpenPBRMaterialParameters));

void WriteOpenPBRParameters(BinaryWriter& writer, const OpenPBRMaterialParameters& parameters)
{
    writer.Bytes(&parameters, kOpenPBRParameterFloatBytes);
    writer.Pod(parameters.geometryThinWalled);
}

bool ReadOpenPBRParameters(BinaryReader& reader, OpenPBRMaterialParameters& parameters)
{
    return reader.Bytes(&parameters, kOpenPBRParameterFloatBytes) && reader.Pod(parameters.geometryThinWalled);
}

// The material's source (version 57, OP11.2b): 0 for a description material, 1 for a Skyrim source followed by its argument
// block (org::materials::skyrim::WriteSkyrimMaterialArguments). A read keeps the block's shader part and its Community Shaders
// PBR record (into the description, OP11.5b) and makes the material from the description again (Material::CreateSkyrimShared):
// the block's surface part is the description's (W266).
constexpr std::uint8_t kPayloadMaterialSourceDescription = 0u;
constexpr std::uint8_t kPayloadMaterialSourceSkyrim = 1u;

void WriteMaterialSource(BinaryWriter& writer, const Material& material)
{
    const auto source = material.GetGraphSource();
    if (!source || source->kind != MaterialGraphSourceKind::Skyrim) {
        writer.Pod(kPayloadMaterialSourceDescription);
        return;
    }
    writer.Pod(kPayloadMaterialSourceSkyrim);
    std::string bytes;
    org::materials::skyrim::WriteSkyrimMaterialArguments(source->skyrim, bytes);
    writer.String(bytes);
}

bool ReadMaterialSource(BinaryReader& reader, std::optional<org::materials::skyrim::ShaderInputs>& skyrimShader, MaterialDescription& desc)
{
    std::uint8_t kind = 0;
    if (!reader.Pod(kind)) return false;
    skyrimShader.reset();
    if (kind == kPayloadMaterialSourceDescription) return true;
    if (kind != kPayloadMaterialSourceSkyrim) return false;
    std::string bytes;
    org::materials::skyrim::SkyrimMaterialArguments arguments;
    if (!reader.String(bytes) || !org::materials::skyrim::ReadSkyrimMaterialArguments(bytes, arguments)) return false;
    skyrimShader = std::move(arguments.shader);
    if (arguments.pbr.Present()) desc.skyrimPbr = std::make_shared<const org::materials::skyrim::CommunityShadersPbrInputs>(arguments.pbr);
    return true;
}

std::shared_ptr<Material> CreatePayloadMaterial(const MaterialDescription& desc,
    const std::optional<org::materials::skyrim::ShaderInputs>& skyrimShader)
{
    return skyrimShader ? Material::CreateSkyrimShared(desc, MaterialSourceFamily::Nif, &*skyrimShader)
                        : Material::CreateShared(desc, MaterialSourceFamily::Nif);
}

// Every field of MaterialDescription, so a cached payload lowers as a fresh import does. A field added to
// MaterialDescription must be added here, to ReadMaterialDescription and to ComputeMaterialHash, with a kPayloadCacheVersion
// bump.
void WriteMaterialDescription(BinaryWriter& writer, const MaterialDescription& desc)
{
    ZoneScopedN("NifLoader::WriteMaterialDescription");
    ZoneText(desc.name.data(), desc.name.size());
    writer.Pod(static_cast<std::uint32_t>(desc.materialModel));
    writer.String(desc.name);
    writer.Pod(desc.diffuseColor);
    writer.Pod(desc.emissiveColor);
    writer.Pod(desc.alphaCutoff);
    writer.Pod(desc.heightMapScale);
    writer.Pod(desc.geometricDisplacementMin);
    writer.Pod(desc.geometricDisplacementMax);
    writer.Pod(desc.negateNormals);
    writer.Pod(desc.invertNormalGreen);
    writer.Pod(desc.forceDoubleSided);
    writer.Pod(desc.enableGeometricDisplacement);
    writer.Pod(desc.geometricDisplacementOptIn);
    writer.Pod(desc.brniflyVertexAlpha);
    writer.Pod(desc.brniflyZBufferWrite);
    writer.Pod(desc.brniflyDecal);
    writer.Pod(desc.brniflyDynamicDecal);
    writer.Pod(desc.brniflyModelSpaceNormals);
    writer.Pod(desc.heightMapFromBaseColorAlpha);
    writer.Pod(desc.textureClampMode);
    writer.Pod(static_cast<std::uint32_t>(desc.objectSurfaceSamplingMode));
    writer.Pod(desc.objectSurfaceUseTriplanarProjection);
    writer.Pod(desc.objectSurfaceUseTripleTapStochastic);
    writer.Pod(desc.objectSurfaceTexelDensity);
    writer.String(desc.staticTextureOverrideSourceName);
    writer.Pod(static_cast<std::uint32_t>(desc.blendState));
    WriteTextureBinding(writer, desc.baseColor, TextureSemantic::BaseColor, true);
    WriteTextureBinding(writer, desc.metallic, TextureSemantic::Metallic, false);
    WriteTextureBinding(writer, desc.roughness, TextureSemantic::Roughness, false);
    WriteTextureBinding(writer, desc.emissive, TextureSemantic::Emissive, true);
    WriteTextureBinding(writer, desc.opacity, TextureSemantic::Opacity, false);
    WriteTextureBinding(writer, desc.aoMap, TextureSemantic::AO, false);
    WriteTextureBinding(writer, desc.heightMap, TextureSemantic::Height, false);
    WriteTextureBinding(writer, desc.normal, TextureSemantic::Normal, false);
    WriteOpenPBRParameters(writer, desc.openPBR);
    writer.Pod(desc.glintEnabled);
    writer.Pod(desc.glint);
    WriteTextureBinding(writer, desc.openPBRTextures.coatColor, TextureSemantic::OpenPBRColor, true);
    WriteTextureBinding(writer, desc.openPBRTextures.coatWeight, TextureSemantic::OpenPBRScalar, false);
    WriteTextureBinding(writer, desc.openPBRTextures.coatRoughness, TextureSemantic::Roughness, false);
    WriteTextureBinding(writer, desc.openPBRTextures.fuzzColor, TextureSemantic::OpenPBRColor, true);
    WriteTextureBinding(writer, desc.openPBRTextures.fuzzWeight, TextureSemantic::OpenPBRScalar, false);
    WriteTextureBinding(writer, desc.openPBRTextures.fuzzRoughness, TextureSemantic::Roughness, false);
    // Version 56: the source fields material lowering reads, the program textures, the UV transform and the registered
    // closure kind (the rest of Material::ToCacheDescription).
    writer.Pod(desc.sourceMaterialIdentity);
    writer.Pod(desc.semanticFamily);
    writer.Pod(static_cast<std::uint32_t>(desc.sourceFamily));
    writer.Pod(desc.surfaceFlags);
    writer.Pod(desc.diagnosticReason);
    writer.Pod(desc.resolvedSpecularF0);
    writer.Pod(desc.legacySpecularColor);
    writer.Pod(desc.legacySpecularStrength);
    writer.Pod(desc.sourceGlossiness);
    writer.Pod(desc.glossToRoughnessConvention);
    writer.Pod(desc.forceVoxelMaterial);
    writer.Pod(desc.uvTransform);
    writer.Pod(static_cast<std::uint32_t>(desc.additionalTextures.size()));
    for (const MaterialAdditionalTexture& additional : desc.additionalTextures) {
        writer.Pod(additional.role);
        writer.Pod(additional.color);
        WriteTextureBinding(writer, additional.binding,
            additional.color ? TextureSemantic::OpenPBRColor : TextureSemantic::OpenPBRScalar, additional.color);
    }
    writer.String(desc.extensionKind.name);
    writer.PodVector(desc.extensionKind.parameters);
    // Version 58: the Skyrim slots the fixed ones do not hold (OP11.4b).
    WriteTextureBinding(writer, desc.skyrimTextures.softLight, TextureSemantic::OpenPBRColor, true);
    WriteTextureBinding(writer, desc.skyrimTextures.environmentMask, TextureSemantic::OpenPBRScalar, false);
    // Version 59: slots 6 and 7 (OP11.5a).
    WriteTextureBinding(writer, desc.skyrimTextures.innerLayer, TextureSemantic::OpenPBRColor, true);
    WriteTextureBinding(writer, desc.skyrimTextures.backlight, TextureSemantic::OpenPBRScalar, false);
}

// Version 56's fields and version 58's (WriteMaterialDescription).
bool ReadMaterialDescriptionTail(
    BinaryReader& reader,
    MaterialDescription& desc,
    const std::vector<std::string>& textureSearchRoots,
    bool loadMaterialTextures)
{
    std::uint32_t sourceFamily = 0;
    std::uint32_t additionalCount = 0;
    if (!reader.Pod(desc.sourceMaterialIdentity) ||
        !reader.Pod(desc.semanticFamily) ||
        !reader.Pod(sourceFamily) ||
        !reader.Pod(desc.surfaceFlags) ||
        !reader.Pod(desc.diagnosticReason) ||
        !reader.Pod(desc.resolvedSpecularF0) ||
        !reader.Pod(desc.legacySpecularColor) ||
        !reader.Pod(desc.legacySpecularStrength) ||
        !reader.Pod(desc.sourceGlossiness) ||
        !reader.Pod(desc.glossToRoughnessConvention) ||
        !reader.Pod(desc.forceVoxelMaterial) ||
        !reader.Pod(desc.uvTransform) ||
        !reader.Pod(additionalCount) || additionalCount > 32u) {
        return false;
    }
    desc.sourceFamily = static_cast<MaterialSourceFamily>(sourceFamily);
    const std::uint8_t clampMode = MaterialTextureClampMode(desc);
    desc.additionalTextures.assign(additionalCount, {});
    for (MaterialAdditionalTexture& additional : desc.additionalTextures) {
        if (!reader.Pod(additional.role) || !reader.Pod(additional.color) ||
            !ReadTextureBinding(reader, additional.binding,
                additional.color ? TextureSemantic::OpenPBRColor : TextureSemantic::OpenPBRScalar, additional.color,
                textureSearchRoots, loadMaterialTextures, clampMode)) {
            return false;
        }
    }
    return reader.String(desc.extensionKind.name) && reader.PodVector(desc.extensionKind.parameters) &&
        desc.extensionKind.parameters.size() <= 64u &&
        ReadTextureBinding(reader, desc.skyrimTextures.softLight, TextureSemantic::OpenPBRColor, true, textureSearchRoots, loadMaterialTextures, clampMode) &&
        ReadTextureBinding(reader, desc.skyrimTextures.environmentMask, TextureSemantic::OpenPBRScalar, false, textureSearchRoots,
            loadMaterialTextures, clampMode) &&
        ReadTextureBinding(reader, desc.skyrimTextures.innerLayer, TextureSemantic::OpenPBRColor, true, textureSearchRoots, loadMaterialTextures, clampMode) &&
        ReadTextureBinding(reader, desc.skyrimTextures.backlight, TextureSemantic::OpenPBRScalar, false, textureSearchRoots, loadMaterialTextures, clampMode);
}

bool ReadMaterialDescription(
    BinaryReader& reader,
    MaterialDescription& desc,
    const std::vector<std::string>& textureSearchRoots,
    bool loadMaterialTextures)
{
    ZoneScopedN("NifLoader::ReadMaterialDescription");
    std::uint32_t model = 0;
    std::uint32_t blend = 0;
    std::uint32_t objectSurfaceSamplingMode = 0;
    if (!reader.Pod(model) ||
        !reader.String(desc.name) ||
        !reader.Pod(desc.diffuseColor) ||
        !reader.Pod(desc.emissiveColor) ||
        !reader.Pod(desc.alphaCutoff) ||
        !reader.Pod(desc.heightMapScale) ||
        !reader.Pod(desc.geometricDisplacementMin) ||
        !reader.Pod(desc.geometricDisplacementMax) ||
        !reader.Pod(desc.negateNormals) ||
        !reader.Pod(desc.invertNormalGreen) ||
        !reader.Pod(desc.forceDoubleSided) ||
        !reader.Pod(desc.enableGeometricDisplacement) ||
        !reader.Pod(desc.geometricDisplacementOptIn) ||
        !reader.Pod(desc.brniflyVertexAlpha) ||
        !reader.Pod(desc.brniflyZBufferWrite) ||
        !reader.Pod(desc.brniflyDecal) ||
        !reader.Pod(desc.brniflyDynamicDecal) ||
        !reader.Pod(desc.brniflyModelSpaceNormals) ||
        !reader.Pod(desc.heightMapFromBaseColorAlpha) ||
        !reader.Pod(desc.textureClampMode) || desc.textureClampMode > 3u ||
        !reader.Pod(objectSurfaceSamplingMode) ||
        !reader.Pod(desc.objectSurfaceUseTriplanarProjection) ||
        !reader.Pod(desc.objectSurfaceUseTripleTapStochastic) ||
        !reader.Pod(desc.objectSurfaceTexelDensity) ||
        !reader.String(desc.staticTextureOverrideSourceName) ||
        !reader.Pod(blend)) {
        return false;
    }
    desc.materialModel = static_cast<MaterialModel>(model);
    desc.objectSurfaceSamplingMode = static_cast<ObjectSurfaceSamplingMode>(objectSurfaceSamplingMode);
    desc.blendState = static_cast<BlendState>(blend);
    const std::uint8_t clampMode = MaterialTextureClampMode(desc);
    // The opacity factor is not read yet: a cut-out with one below 1 keeps its coverage at the cutoff of a factor of 1.
    const std::uint8_t alphaCoverage = AlphaCoverageReference(desc.blendState == BlendState::BLEND_STATE_MASK, desc.alphaCutoff, desc.diffuseColor.w);
    return ReadTextureBinding(reader, desc.baseColor, TextureSemantic::BaseColor, true, textureSearchRoots, loadMaterialTextures, clampMode, alphaCoverage) &&
        ReadTextureBinding(reader, desc.metallic, TextureSemantic::Metallic, false, textureSearchRoots, loadMaterialTextures, clampMode) &&
        ReadTextureBinding(reader, desc.roughness, TextureSemantic::Roughness, false, textureSearchRoots, loadMaterialTextures, clampMode) &&
        ReadTextureBinding(reader, desc.emissive, TextureSemantic::Emissive, true, textureSearchRoots, loadMaterialTextures, clampMode) &&
        ReadTextureBinding(reader, desc.opacity, TextureSemantic::Opacity, false, textureSearchRoots, loadMaterialTextures, clampMode) &&
        ReadTextureBinding(reader, desc.aoMap, TextureSemantic::AO, false, textureSearchRoots, loadMaterialTextures, clampMode) &&
        ReadTextureBinding(reader, desc.heightMap, TextureSemantic::Height, false, textureSearchRoots, loadMaterialTextures, clampMode) &&
        ReadTextureBinding(reader, desc.normal, TextureSemantic::Normal, false, textureSearchRoots, loadMaterialTextures, clampMode) &&
        ReadOpenPBRParameters(reader, desc.openPBR) &&
        reader.Pod(desc.glintEnabled) &&
        reader.Pod(desc.glint) &&
        ReadTextureBinding(reader, desc.openPBRTextures.coatColor, TextureSemantic::OpenPBRColor, true, textureSearchRoots, loadMaterialTextures, clampMode) &&
        ReadTextureBinding(reader, desc.openPBRTextures.coatWeight, TextureSemantic::OpenPBRScalar, false, textureSearchRoots, loadMaterialTextures, clampMode) &&
        ReadTextureBinding(reader, desc.openPBRTextures.coatRoughness, TextureSemantic::Roughness, false, textureSearchRoots, loadMaterialTextures, clampMode) &&
        ReadTextureBinding(reader, desc.openPBRTextures.fuzzColor, TextureSemantic::OpenPBRColor, true, textureSearchRoots, loadMaterialTextures, clampMode) &&
        ReadTextureBinding(reader, desc.openPBRTextures.fuzzWeight, TextureSemantic::OpenPBRScalar, false, textureSearchRoots, loadMaterialTextures, clampMode) &&
        ReadTextureBinding(reader, desc.openPBRTextures.fuzzRoughness, TextureSemantic::Roughness, false, textureSearchRoots, loadMaterialTextures, clampMode) &&
        ReadMaterialDescriptionTail(reader, desc, textureSearchRoots, loadMaterialTextures);
}

void WriteObjectReyesAtlasBakeData(
    BinaryWriter& writer,
    const std::shared_ptr<const Mesh::ObjectReyesAtlasBakeData>& data)
{
    const std::uint8_t hasData = data ? 1u : 0u;
    writer.Pod(hasData);
    if (!data) {
        return;
    }

    writer.Pod(data->atlasWidth);
    writer.Pod(data->atlasHeight);
    writer.Pod(data->atlasUvSetIndex);
    writer.Pod(data->texelsPerUnit);
    writer.Pod(data->blendWidthObjectUnits);
	writer.String(data->storageFormat);
    writer.PodVector(data->positions);
    writer.PodVector(data->normals);
    writer.PodVector(data->atlasUvs);
    const std::uint64_t uvSetCount = data->uvSets.size();
    writer.Pod(uvSetCount);
    for (const auto& uvSet : data->uvSets) {
        writer.PodVector(uvSet);
    }
    writer.PodVector(data->indices);
    writer.PodVector(data->triangleMaterialIndices);
    WriteStringVector(writer, data->sourceMaterialNames);

    const std::uint64_t sourceMaterialCount = data->sourceMaterials.size();
    writer.Pod(sourceMaterialCount);
    for (const MaterialDescription& desc : data->sourceMaterials) {
        WriteMaterialDescription(writer, desc);
    }
}

bool ReadObjectReyesAtlasBakeData(
    BinaryReader& reader,
    std::shared_ptr<const Mesh::ObjectReyesAtlasBakeData>& data,
    const std::vector<std::string>& textureSearchRoots,
    bool loadMaterialTextures)
{
    std::uint8_t hasData = 0u;
    if (!reader.Pod(hasData)) {
        return false;
    }
    if (hasData == 0u) {
        data.reset();
        return true;
    }

    auto mutableData = std::make_shared<Mesh::ObjectReyesAtlasBakeData>();
    if (!reader.Pod(mutableData->atlasWidth) ||
        !reader.Pod(mutableData->atlasHeight) ||
        !reader.Pod(mutableData->atlasUvSetIndex) ||
        !reader.Pod(mutableData->texelsPerUnit) ||
        !reader.Pod(mutableData->blendWidthObjectUnits) ||
		!reader.String(mutableData->storageFormat) ||
        !reader.PodVector(mutableData->positions) ||
        !reader.PodVector(mutableData->normals) ||
        !reader.PodVector(mutableData->atlasUvs)) {
        return false;
    }
    std::uint64_t uvSetCount = 0u;
    if (!reader.Pod(uvSetCount) || uvSetCount > 64u) {
        return false;
    }
    mutableData->uvSets.resize(static_cast<std::size_t>(uvSetCount));
    for (auto& uvSet : mutableData->uvSets) {
        if (!reader.PodVector(uvSet)) {
            return false;
        }
    }
    if (!reader.PodVector(mutableData->indices) ||
        !reader.PodVector(mutableData->triangleMaterialIndices) ||
        !ReadStringVector(reader, mutableData->sourceMaterialNames)) {
        return false;
    }

    std::uint64_t sourceMaterialCount = 0;
    if (!reader.Count(sourceMaterialCount, 1024u, sizeof(std::uint64_t))) {
        return false;
    }
    mutableData->sourceMaterials.resize(static_cast<std::size_t>(sourceMaterialCount));
    for (MaterialDescription& desc : mutableData->sourceMaterials) {
        if (!ReadMaterialDescription(reader, desc, textureSearchRoots, loadMaterialTextures)) {
            return false;
        }
    }

    const std::size_t vertexCount = mutableData->positions.size();
    const std::size_t triangleCount = mutableData->indices.size() / 3u;
    if (mutableData->atlasWidth == 0u ||
        mutableData->atlasHeight == 0u ||
        mutableData->atlasWidth > 16384u ||
        mutableData->atlasHeight > 16384u ||
        !std::isfinite(mutableData->texelsPerUnit) ||
        mutableData->texelsPerUnit <= 0.0f ||
        mutableData->normals.size() != vertexCount ||
        mutableData->atlasUvs.size() != vertexCount ||
        mutableData->indices.empty() ||
        mutableData->indices.size() % 3u != 0u ||
        mutableData->triangleMaterialIndices.size() != triangleCount ||
        mutableData->sourceMaterialNames.size() != mutableData->sourceMaterials.size() ||
        mutableData->sourceMaterials.empty()) {
        return false;
    }
    for (const auto& uvSet : mutableData->uvSets) {
        if (!uvSet.empty() && uvSet.size() != vertexCount) {
            return false;
        }
    }
    if (vertexCount > 10000000u || mutableData->indices.size() > 30000000u) {
        return false;
    }
    for (const std::uint32_t index : mutableData->indices) {
        if (index >= vertexCount) {
            return false;
        }
    }
    for (const std::uint32_t materialIndex : mutableData->triangleMaterialIndices) {
        if (materialIndex >= mutableData->sourceMaterials.size()) {
            return false;
        }
    }

    data = std::move(mutableData);
    return true;
}

void WritePrebuilt(BinaryWriter& writer, const org::clod::ClusterLODPrebuiltData& data)
{
    writer.PodVector(data.groups);
    writer.PodVector(data.segments);
    writer.PodVector(data.segmentBounds);
    writer.Pod(data.objectBoundingSphere);
    writer.PodVector(data.groupChunks);
    writer.PodVector(data.groupDiskLocators);
    writer.PodVector(data.pageDiskLocators);
    writer.PodVector(data.groupPageReferences);
    writer.PodVector(data.groupPageReferenceOffsets);
    writer.Pod(data.trianglePageCount);
    writer.Pod(data.voxelPageBase);
    writer.Pod(data.voxelPageCount);
    writer.String(data.cacheSource.sourceIdentifier);
    writer.String(data.cacheSource.primPath);
    writer.String(data.cacheSource.subsetName);
    writer.Pod(data.cacheSource.buildConfigHash);
    writer.WString(data.cacheSource.containerFileName);
    writer.PodVector(data.nodes);
    writer.PodVector(data.nodeSkinningInfos);
    writer.PodVector(data.nodeBoneIndices);
    writer.Pod(data.nodeBoneLimit);
    writer.PodVector(data.lodNodeRanges);
    writer.PodVector(data.lodLevelRoots);
    writer.PodVector(data.assemblyTransforms);
    writer.PodVector(data.assemblyInstances);
    writer.PodVector(data.assemblyBoneRemaps);
    writer.PodVector(data.assemblyBoneRemapIndices);
    writer.Pod(data.assemblySkeletonArtifact.id.digest);
    writer.Pod(data.assemblySkeletonArtifact.schemaVersion);
    writer.Pod(data.assemblySkeletonArtifact.jointCount);
    writer.PodVector(data.partRecords);
    writer.Pod(data.rootPartIndex);
    writer.Pod(data.maxDepth);
    writer.Pod(data.maxTraversalDepth);
}

void WriteObjectReyesAtlasCacheIdentity(
	BinaryWriter& writer,
	const std::optional<br::import::ObjectReyesAtlasCacheIdentity>& identity)
{
	const bool present = identity.has_value();
	writer.Pod(present);
	if (!present) return;
	writer.Pod(identity->schemaVersion);
	writer.String(identity->canonicalNifPath);
	writer.String(identity->nifContentHash);
	writer.String(identity->reyesConfigHash);
	writer.Pod(identity->clodAssetSettingsHash);
}

bool ReadObjectReyesAtlasCacheIdentity(
	BinaryReader& reader,
	std::optional<br::import::ObjectReyesAtlasCacheIdentity>& identity)
{
	bool present = false;
	if (!reader.Pod(present)) return false;
	if (!present) {
		identity.reset();
		return true;
	}
	br::import::ObjectReyesAtlasCacheIdentity value;
	if (!reader.Pod(value.schemaVersion) ||
		!reader.String(value.canonicalNifPath) ||
		!reader.String(value.nifContentHash) ||
		!reader.String(value.reyesConfigHash) ||
		!reader.Pod(value.clodAssetSettingsHash) ||
		value.schemaVersion != br::import::kObjectReyesAtlasCacheSchemaVersion) {
		return false;
	}
	identity = std::move(value);
	return true;
}

bool ReadPrebuilt(BinaryReader& reader, org::clod::ClusterLODPrebuiltData& data)
{
    return reader.PodVector(data.groups) &&
        reader.PodVector(data.segments) &&
        reader.PodVector(data.segmentBounds) &&
        reader.Pod(data.objectBoundingSphere) &&
        reader.PodVector(data.groupChunks) &&
        reader.PodVector(data.groupDiskLocators) &&
        reader.PodVector(data.pageDiskLocators) &&
        reader.PodVector(data.groupPageReferences) &&
        reader.PodVector(data.groupPageReferenceOffsets) &&
        reader.Pod(data.trianglePageCount) &&
        reader.Pod(data.voxelPageBase) &&
        reader.Pod(data.voxelPageCount) &&
        reader.String(data.cacheSource.sourceIdentifier) &&
        reader.String(data.cacheSource.primPath) &&
        reader.String(data.cacheSource.subsetName) &&
        reader.Pod(data.cacheSource.buildConfigHash) &&
        reader.WString(data.cacheSource.containerFileName) &&
        reader.PodVector(data.nodes) &&
        reader.PodVector(data.nodeSkinningInfos) &&
        reader.PodVector(data.nodeBoneIndices) &&
        reader.Pod(data.nodeBoneLimit) &&
        reader.PodVector(data.lodNodeRanges) &&
        reader.PodVector(data.lodLevelRoots) &&
        reader.PodVector(data.assemblyTransforms) &&
        reader.PodVector(data.assemblyInstances) &&
        reader.PodVector(data.assemblyBoneRemaps) &&
        reader.PodVector(data.assemblyBoneRemapIndices) &&
        reader.Pod(data.assemblySkeletonArtifact.id.digest) &&
        reader.Pod(data.assemblySkeletonArtifact.schemaVersion) &&
        reader.Pod(data.assemblySkeletonArtifact.jointCount) &&
        reader.PodVector(data.partRecords) &&
        reader.Pod(data.rootPartIndex) &&
        reader.Pod(data.maxDepth) &&
        reader.Pod(data.maxTraversalDepth);
}

bool PrebuiltContainsObjectReyesAtlasUvSet(
	const org::clod::ClusterLODPrebuiltData& prebuilt,
	std::uint32_t requiredUvSetIndex)
{
	if (prebuilt.trianglePageCount == 0u ||
		prebuilt.trianglePageCount > prebuilt.pageDiskLocators.size()) {
		return false;
	}
	const std::wstring containerPath = org::clod::CLodCache::ResolveContainerPath(prebuilt.cacheSource);
	if (containerPath.empty()) {
		return false;
	}
	std::shared_ptr<const org::clod::CLodCache::MappedContainerLease> container;
	if (!org::clod::CLodCache::AcquireMappedContainer(
		containerPath,
		static_cast<std::uint32_t>(prebuilt.pageDiskLocators.size()),
		container)) {
		return false;
	}
	for (std::uint32_t pageIndex = 0u; pageIndex < prebuilt.trianglePageCount; ++pageIndex) {
		const auto& locator = prebuilt.pageDiskLocators[pageIndex];
		std::span<const std::byte> page;
		if (locator.blobSizeBytes < sizeof(org::clod::CLodPageHeader) ||
			!container->GetBlob(locator.blobOffset, locator.blobSizeBytes, page) ||
			page.size() < sizeof(org::clod::CLodPageHeader)) {
			return false;
		}
		org::clod::CLodPageHeader header{};
		std::memcpy(std::addressof(header), page.data(), sizeof(header));
		if (header.formatAndKind != org::clod::CLOD_TRIANGLE_PAGE_MAGIC ||
			requiredUvSetIndex >= header.attributeSetCount) {
			return false;
		}
	}
	return true;
}

std::optional<SkeletonArtifactReference> SaveWindSkeletonArtifact(const Skeleton& skeleton, std::string* error)
{
    const auto names = skeleton.GetBoneNames();
    const auto parents = skeleton.GetParentIndices();
    const auto inverseBinds = skeleton.GetInverseBindMatrices();
    const auto bindGlobals = skeleton.GetBindGlobalMatrices();
    const auto groups = skeleton.GetWindSimulationGroupIndices();
    if (names.empty() || parents.size() != names.size() || inverseBinds.size() != names.size() ||
        bindGlobals.size() != names.size() || groups.size() != names.size()) {
        if (error) *error = "wind skeleton arrays are not aligned";
        return std::nullopt;
    }
    ClusterLODAssemblySkeletonData source;
    source.jointNames.assign(names.begin(), names.end());
    source.parentIndices.assign(parents.begin(), parents.end());
    source.inverseBindMatrices.resize(names.size());
    source.bindGlobalMatrices.resize(names.size());
    source.restLocalMatrices.resize(names.size());
    source.windSimulationGroupIndices.assign(groups.begin(), groups.end());
    source.windProfileIdentity = std::string(skeleton.GetWindProfileIdentity());
    source.dynamicWindMetadata = skeleton.GetDynamicWindMetadata();
    for (std::size_t joint = 0; joint < names.size(); ++joint) {
        DirectX::XMStoreFloat4x4(&source.inverseBindMatrices[joint], inverseBinds[joint]);
        DirectX::XMStoreFloat4x4(&source.bindGlobalMatrices[joint], bindGlobals[joint]);
        const auto parent = parents[joint];
        const auto restLocal = parent >= 0
            ? bindGlobals[joint] * DirectX::XMMatrixInverse(nullptr, bindGlobals[static_cast<std::size_t>(parent)])
            : bindGlobals[joint];
        DirectX::XMStoreFloat4x4(&source.restLocalMatrices[joint], restLocal);
    }
    return SkeletonArtifactCache::Save(source, error);
}

bool WritePayloadCache(
    const fs::path& cachePath,
    const std::string& normalizedCacheKey,
    const std::string& pathHash,
    const std::string& contentHash,
    const std::vector<std::string>& textureSearchRoots,
    const USDLoader::ImportedAssetPayload& payload)
{
    ZoneScopedN("NifLoader::WritePayloadCache");
    ZoneText(normalizedCacheKey.data(), normalizedCacheKey.size());
    TracyPlot("SARP.Import.NifMeta.Write.MeshCount", static_cast<int64_t>(payload.meshes.size()));
    TracyPlot("SARP.Import.NifMeta.Write.PartCount", static_cast<int64_t>(payload.parts.size()));

    // A NIF that converts to nothing renderable is cached as an empty payload (no meshes, no parts), so later
    // loads report "no renderable meshes" without converting it again. A payload with meshes but no parts, or
    // the reverse, is malformed and never cached.
    if (payload.meshes.empty() != payload.parts.empty()) {
		spdlog::debug(
			"nif_asset_payload_cache: refusing to cache payload with {} mesh(es) and {} part(s) for '{}'",
            payload.meshes.size(),
            payload.parts.size(),
            normalizedCacheKey);
        return false;
    }

    const fs::path payloadPath = cachePath;
	fs::path temporaryPath = cachePath;
	temporaryPath += ".tmp";
    std::error_code ec;
    fs::create_directories(payloadPath.parent_path(), ec);
    BinaryWriter writer(temporaryPath);
    if (!writer) {
        return false;
    }

    const std::uint32_t magic = 0x50524153u; // SARP
    const std::uint32_t version = kPayloadCacheVersion;
    const std::uint64_t converterFingerprint = br::generated::kNifConverterFingerprint;
    writer.Pod(magic);
    writer.Pod(version);
    writer.Pod(converterFingerprint);
    writer.String(normalizedCacheKey);
    writer.String(pathHash);
    writer.String(contentHash);
    writer.String(payload.cacheSourceVersion);
    WriteStringVector(writer, textureSearchRoots);
    WriteObjectReyesAtlasCacheIdentity(writer, payload.objectReyesAtlasCacheIdentity);

    std::unordered_map<const Mesh*, std::uint32_t> meshIndices;
    {
        ZoneScopedN("NifLoader::WritePayloadCache::BuildMeshIndex");
        for (std::uint32_t i = 0; i < payload.meshes.size(); ++i) {
            meshIndices[payload.meshes[i].get()] = i;
        }
    }

    const std::uint64_t meshCount = payload.meshes.size();
    writer.Pod(meshCount);
    for (std::uint64_t meshIndex = 0; meshIndex < payload.meshes.size(); ++meshIndex) {
        ZoneScopedN("NifLoader::WritePayloadCache::Mesh");
        const auto& mesh = payload.meshes[static_cast<std::size_t>(meshIndex)];
        if (!mesh || !mesh->material) {
            return false;
        }
        MaterialDescription desc = mesh->material->ToCacheDescription();
        ZoneText(desc.name.data(), desc.name.size());
        std::uint64_t materialHash = 0;
        {
            ZoneScopedN("NifLoader::WritePayloadCache::Mesh::ComputeMaterialHash");
            materialHash = ComputeMaterialHash(*mesh->material);
        }
        WriteMaterialDescription(writer, mesh->material->ToCacheDescription());
        WriteMaterialSource(writer, *mesh->material);
        org::clod::ClusterLODPrebuiltData prebuiltData = mesh->GetClusterLODPrebuiltData();
        if (prebuiltData.assemblySkeletonArtifact.Empty() && mesh->HasBaseSkin() &&
            mesh->GetBaseSkin()->HasWindSimulationGroups()) {
            std::string artifactError;
            if (auto artifact = SaveWindSkeletonArtifact(*mesh->GetBaseSkin(), &artifactError)) {
                prebuiltData.assemblySkeletonArtifact = *artifact;
                spdlog::info(
                    "NIF TREE metadata cache linked BRSKEL: game='{}' artifact={} joints={}.",
                    normalizedCacheKey,
                    artifact->id.ToString(),
                    artifact->jointCount);
            } else {
                spdlog::error(
                    "NIF TREE procedural-wind cache refused to inline skeleton for '{}': {}",
                    normalizedCacheKey,
                    artifactError);
                return false;
            }
        }
        {
            ZoneScopedN("NifLoader::WritePayloadCache::Mesh::WritePrebuilt");
            writer.Pod(materialHash);
            WritePrebuilt(writer, prebuiltData);
            WriteObjectReyesAtlasBakeData(writer, mesh->GetObjectReyesAtlasBakeData());
        }
        const auto& meshCB = mesh->GetGeometryInfo();
        {
            ZoneScopedN("NifLoader::WritePayloadCache::Mesh::WriteSkinning");
            writer.Pod(meshCB.vertexFlags);
            writer.Pod(meshCB.vertexByteSize);
            writer.Pod(meshCB.skinningVertexByteSize);
            WriteStringVector(writer, mesh->GetSkinJointNames());
            writer.PodVector(mesh->GetSkinJointSourceIndices());
            const auto& inverseBinds = mesh->GetSkinInverseBindMatrices();
            const std::uint64_t inverseBindCount = inverseBinds.size();
            writer.Pod(inverseBindCount);
            for (const auto& matrix : inverseBinds) {
                WriteMatrix(writer, matrix);
            }
            const CachedSkeletonStorage skeletonStorage = !prebuiltData.assemblySkeletonArtifact.Empty()
                ? CachedSkeletonStorage::SharedArtifact
                : (mesh->HasBaseSkin() ? CachedSkeletonStorage::Inline : CachedSkeletonStorage::None);
            writer.Pod(skeletonStorage);
            if (skeletonStorage == CachedSkeletonStorage::Inline) {
                const auto skeleton = mesh->GetBaseSkin();
                const auto boneNames = skeleton->GetBoneNames();
                const auto parents = skeleton->GetParentIndices();
                const auto skeletonInverseBinds = skeleton->GetInverseBindMatrices();
                const std::uint64_t boneCount = boneNames.size();
                writer.Pod(boneCount);
                for (const auto& name : boneNames) {
                    writer.String(name);
                }
                writer.PodVector(std::vector<std::int32_t>(parents.begin(), parents.end()));
                const std::uint64_t skeletonBindCount = skeletonInverseBinds.size();
                writer.Pod(skeletonBindCount);
                for (const auto& matrix : skeletonInverseBinds) {
                    WriteMatrix(writer, matrix);
                }
            }
        }
    }

    const std::uint64_t partCount = payload.parts.size();
    writer.Pod(partCount);
    {
        ZoneScopedN("NifLoader::WritePayloadCache::Parts");
        for (const auto& part : payload.parts) {
            writer.String(part.name);
            WriteMatrix(writer, part.localMatrix);
            writer.Pod(part.skinnedShapeIndex);
            const std::uint64_t partMeshCount = part.meshes.size();
            writer.Pod(partMeshCount);
            for (const auto& mesh : part.meshes) {
                auto it = meshIndices.find(mesh.get());
                const std::uint32_t meshIndex = it == meshIndices.end() ? UINT32_MAX : it->second;
                writer.Pod(meshIndex);
            }
            WritePrototypeGeometryVector(writer, part.prototypeGeometries);
        }
    }
    if (!writer.Close()) {
		fs::remove(temporaryPath, ec);
		return false;
	}
	org::clod::CachePack::NoteFileChanged(payloadPath);
	GetRetainedCacheFiles().Forget(payloadPath);
	if (!MoveFileExW(
		temporaryPath.c_str(),
		payloadPath.c_str(),
		MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
		fs::remove(temporaryPath, ec);
		return false;
	}
	return true;
}

// sourceVersion: the copy of the NIF the payload must have been made from; empty accepts any.
std::optional<USDLoader::ImportedAssetPayload> TryLoadPayloadCache(
    const fs::path& cachePath,
    const std::string& normalizedCacheKey,
    const std::string& pathHash,
    const std::string& contentHash,
    std::string_view sourceVersion,
    bool loadMaterialTextures,
    std::string* loadedContentHash = nullptr,
    bool loadPrototypeGeometry = true)
{
    BT_ZONE_SCOPE("NifLoader::TryLoadPayloadCache");
    const auto cachePathText = org::PathText(cachePath);
    ZoneText(cachePathText.data(), cachePathText.size());
    BinaryReader reader(cachePath);
    if (!reader) {
        return std::nullopt;
    }

    std::uint32_t magic = 0;
    std::uint32_t version = 0;
    std::string fileKey;
    std::string filePathHash;
    std::string fileContentHash;
    std::string fileSourceVersion;
    std::uint64_t converterFingerprint = 0;
    if (!reader.Pod(magic) || !reader.Pod(version) ||
        magic != 0x50524153u || version != kPayloadCacheVersion ||
        !reader.Pod(converterFingerprint) || converterFingerprint != br::generated::kNifConverterFingerprint ||
        !reader.String(fileKey) || !reader.String(filePathHash) || !reader.String(fileContentHash) ||
        fileKey != normalizedCacheKey || filePathHash != pathHash ||
        (fileContentHash != contentHash && CacheContentFileKey(fileContentHash) != contentHash) ||
        !reader.String(fileSourceVersion) || (!sourceVersion.empty() && fileSourceVersion != sourceVersion)) {
        return std::nullopt;
    }
    if (loadedContentHash) {
        *loadedContentHash = fileContentHash;
    }

    std::vector<std::string> textureSearchRoots;
    if (!ReadStringVector(reader, textureSearchRoots)) {
        return std::nullopt;
    }
    USDLoader::ImportedAssetPayload payload;
    payload.cacheTextureSearchRoots = textureSearchRoots;
    payload.cacheSourceVersion = std::move(fileSourceVersion);
    if (!ReadObjectReyesAtlasCacheIdentity(reader, payload.objectReyesAtlasCacheIdentity)) {
		return std::nullopt;
	}
    std::uint64_t meshCount = 0;
    if (!reader.Count(meshCount, 100000u, sizeof(std::uint64_t))) {
        return std::nullopt;
    }
    payload.meshes.reserve(static_cast<std::size_t>(meshCount));
    payload.meshMaterialHashes.reserve(static_cast<std::size_t>(meshCount));
    TracyPlot("SARP.Import.NifMeta.Read.MeshCount", static_cast<int64_t>(meshCount));
    for (std::uint64_t meshIndex = 0; meshIndex < meshCount; ++meshIndex) {
        BT_ZONE_SCOPE("NifLoader::TryLoadPayloadCache::Mesh");
        MaterialDescription desc{};
        std::optional<org::materials::skyrim::ShaderInputs> skyrimShader;
        org::clod::ClusterLODPrebuiltData prebuilt{};
        std::shared_ptr<const Mesh::ObjectReyesAtlasBakeData> atlasBakeData;
        std::uint64_t materialHash = 0;
        {
            BT_ZONE_SCOPE("NifLoader::TryLoadPayloadCache::Mesh::ReadMaterialAndPrebuilt");
            if (!ReadMaterialDescription(reader, desc, textureSearchRoots, loadMaterialTextures) ||
                !ReadMaterialSource(reader, skyrimShader, desc) ||
                !reader.Pod(materialHash) ||
                !ReadPrebuilt(reader, prebuilt) ||
                !ReadObjectReyesAtlasBakeData(reader, atlasBakeData, textureSearchRoots, loadMaterialTextures)) {
                return std::nullopt;
            }
        }
        const std::uint64_t expectedBuildConfigHash =
            org::clod::CLodCache::ComputeBuildConfigHash(prebuilt.cacheSource.sourceIdentifier);
        if (prebuilt.cacheSource.buildConfigHash != expectedBuildConfigHash) {
            spdlog::info(
                "nif_asset_payload_cache: stale CLod build config for '{}' mesh={} cached=0x{:016X} expected=0x{:016X}",
                normalizedCacheKey,
                meshIndex,
                prebuilt.cacheSource.buildConfigHash,
                expectedBuildConfigHash);
            return std::nullopt;
        }
        // The payload has its own copy of the entry's metadata, so only this makes the import below build the entry again.
        if (org::clod::CLodCache::IsMarkedDamaged(prebuilt.cacheSource)) {
            spdlog::info("nif_asset_payload_cache: the CLod cache entry of '{}' mesh={} has a damaged page", normalizedCacheKey, meshIndex);
            return std::nullopt;
        }
		if (desc.objectSurfaceSamplingMode == ObjectSurfaceSamplingMode::AtlasBakedHeight) {
			const std::string uvIdentityMarker =
				"#object_reyes_atlas_uv=" + std::to_string(desc.heightMap.uvSetIndex);
			if (prebuilt.cacheSource.sourceIdentifier.find(uvIdentityMarker) == std::string::npos) {
				spdlog::warn(
					"nif_asset_payload_cache: rejecting Object Reyes mesh {} for '{}' because its validated CLod identity does not contain atlas UV set {}",
					meshIndex,
					normalizedCacheKey,
					desc.heightMap.uvSetIndex);
				return std::nullopt;
			}
		}
        if (prebuilt.nodeSkinningInfos.size() != prebuilt.nodes.size() ||
            prebuilt.nodeBoneLimit < 1u || prebuilt.nodeBoneLimit > org::clod::CLOD_NODE_BONE_LIMIT_HARD_MAX) {
            spdlog::info(
                "nif_asset_payload_cache: invalid CLod node skinning metadata for '{}' mesh={} nodes={} infos={} limit={}",
                normalizedCacheKey,
                meshIndex,
                prebuilt.nodes.size(),
                prebuilt.nodeSkinningInfos.size(),
                prebuilt.nodeBoneLimit);
            return std::nullopt;
        }
        ZoneText(desc.name.data(), desc.name.size());
        const SkeletonArtifactReference skeletonArtifact = prebuilt.assemblySkeletonArtifact;
        std::uint32_t vertexFlags = 0;
        std::uint32_t vertexByteSize = 0;
        std::uint32_t skinningVertexByteSize = 0;
        if (!reader.Pod(vertexFlags) || !reader.Pod(vertexByteSize) || !reader.Pod(skinningVertexByteSize)) {
            return std::nullopt;
        }
        std::shared_ptr<Mesh> mesh;
        {
            BT_ZONE_SCOPE("NifLoader::TryLoadPayloadCache::Mesh::CreateMesh");
            auto material = CreatePayloadMaterial(desc, skyrimShader);
            if (desc.objectSurfaceSamplingMode == ObjectSurfaceSamplingMode::AtlasBakedHeight) {
                const auto materialData = material->GetData();
                spdlog::info(
                    "nif_meta_cache=atlas_material game='{}' material='{}' height='{}' flags=0x{:x} blend={} rasterFlags=0x{:x} geomEnabled={} heightUv={} heightSourcePathOnly={}",
                    normalizedCacheKey,
                    desc.name,
                    desc.heightMap.sourcePath,
                    materialData.materialFlags,
                    material->Technique().BlendBits(),
                    static_cast<std::uint32_t>(material->Technique().rasterFlags),
                    materialData.geometricDisplacementEnabled,
                    materialData.heightUvSetIndex,
                    desc.heightMap.texture ? 0 : 1);
            }
            auto vertices = std::make_unique<std::vector<std::byte>>();
            std::vector<UINT32> indices;
            std::vector<MeshUvSetData> uvSets;
            mesh = Mesh::CreateSharedFromIngest(
                std::move(vertices),
                vertexByteSize,
                std::nullopt,
                skinningVertexByteSize,
                std::move(indices),
                std::move(uvSets),
                material,
                vertexFlags,
                std::move(prebuilt),
                MeshCpuDataPolicy::ReleaseAfterUpload);
        }
        if (!mesh) {
            return std::nullopt;
        }
        mesh->SetObjectReyesAtlasBakeData(std::move(atlasBakeData));
        std::vector<std::string> jointNames;
        std::vector<std::uint32_t> jointSourceIndices;
        if (!ReadStringVector(reader, jointNames) || !reader.PodVector(jointSourceIndices)) {
            return std::nullopt;
        }
        mesh->SetSkinJointNames(std::move(jointNames));
        mesh->SetSkinJointSourceIndices(std::move(jointSourceIndices));
        std::uint64_t inverseBindCount = 0;
        if (!reader.Count(inverseBindCount, 100000u, sizeof(DirectX::XMFLOAT4X4))) {
            return std::nullopt;
        }
        std::vector<DirectX::XMMATRIX> inverseBinds;
        inverseBinds.resize(static_cast<std::size_t>(inverseBindCount));
        for (auto& matrix : inverseBinds) {
            if (!ReadMatrix(reader, matrix)) {
                return std::nullopt;
            }
        }
        mesh->SetSkinInverseBindMatrices(std::move(inverseBinds));
        CachedSkeletonStorage skeletonStorage = CachedSkeletonStorage::None;
        if (!reader.Pod(skeletonStorage) || skeletonStorage > CachedSkeletonStorage::Inline) {
            return std::nullopt;
        }
        if (skeletonStorage == CachedSkeletonStorage::SharedArtifact) {
            if (skeletonArtifact.Empty()) {
                return std::nullopt;
            }
            std::string artifactError;
            auto baseSkeleton = SkeletonArtifactCache::ResolveSkeleton(skeletonArtifact, &artifactError);
            if (!baseSkeleton) {
                spdlog::warn(
                    "nif_asset_payload_cache: skeleton artifact {} could not be resolved for '{}': {}",
                    skeletonArtifact.id.ToString(), normalizedCacheKey, artifactError);
                return std::nullopt;
            }
            mesh->SetBaseSkin(std::move(baseSkeleton));
        }
        else if (skeletonStorage == CachedSkeletonStorage::Inline) {
            std::vector<std::string> boneNames;
            std::vector<std::int32_t> parents;
            if (!ReadStringVector(reader, boneNames) || !reader.PodVector(parents) || parents.size() != boneNames.size()) {
                return std::nullopt;
            }
            // The skeleton indexes its bones by these; a negative one marks a root.
            if (std::ranges::any_of(parents, [&](std::int32_t parent) { return parent >= static_cast<std::int32_t>(parents.size()); })) {
                return std::nullopt;
            }
            std::uint64_t skeletonBindCount = 0;
            if (!reader.Count(skeletonBindCount, 100000u, sizeof(DirectX::XMFLOAT4X4))) {
                return std::nullopt;
            }
            std::vector<DirectX::XMMATRIX> skeletonInverseBinds;
            skeletonInverseBinds.resize(static_cast<std::size_t>(skeletonBindCount));
            for (auto& matrix : skeletonInverseBinds) {
                if (!ReadMatrix(reader, matrix)) {
                    return std::nullopt;
                }
            }
            mesh->SetBaseSkin(std::make_shared<Skeleton>(std::move(boneNames), std::move(parents), std::move(skeletonInverseBinds)));
        }
        payload.meshes.push_back(std::move(mesh));
        payload.meshMaterialHashes.push_back(materialHash);
    }

    std::uint64_t partCount = 0;
    if (!reader.Count(partCount, 100000u, sizeof(DirectX::XMFLOAT4X4))) {
        return std::nullopt;
    }
    {
        BT_ZONE_SCOPE("NifLoader::TryLoadPayloadCache::Parts");
        TracyPlot("SARP.Import.NifMeta.Read.PartCount", static_cast<int64_t>(partCount));
        payload.parts.reserve(static_cast<std::size_t>(partCount));
        for (std::uint64_t partIndex = 0; partIndex < partCount; ++partIndex) {
            USDLoader::RenderablePartPayload part;
            if (!reader.String(part.name) || !ReadMatrix(reader, part.localMatrix) || !reader.Pod(part.skinnedShapeIndex)) {
                return std::nullopt;
            }
            std::uint64_t partMeshCount = 0;
            if (!reader.Count(partMeshCount, 100000u, sizeof(std::uint32_t))) {
                return std::nullopt;
            }
            part.meshes.reserve(static_cast<std::size_t>(partMeshCount));
            for (std::uint64_t i = 0; i < partMeshCount; ++i) {
                std::uint32_t meshIndex = UINT32_MAX;
                if (!reader.Pod(meshIndex) || meshIndex >= payload.meshes.size()) {
                    return std::nullopt;
                }
                part.meshes.push_back(payload.meshes[meshIndex]);
            }
            if (!ReadPrototypeGeometryVector(reader, part.prototypeGeometries, loadPrototypeGeometry)) {
                return std::nullopt;
            }
            payload.parts.push_back(std::move(part));
        }
    }
    return payload;
}

// Tells a file from another put in its place, without reading it. For callers whose settings name no source version.
std::string MeasureSourceVersion(const fs::path& path)
{
    std::error_code ec;
    const fs::directory_entry entry(path, ec);
    const auto size = entry.file_size(ec);
    if (ec) {
        return {};
    }
    const auto time = entry.last_write_time(ec);
    if (ec) {
        return {};
    }
    return "file:" + std::to_string(size) + ":" + std::to_string(time.time_since_epoch().count());
}

} // namespace

std::vector<std::byte> EncodeMaterial(const Material& material, const std::vector<std::string>& textureSearchRoots)
{
    std::ostringstream stream(std::ios::binary);
    BinaryWriter writer(stream);
    writer.Pod(kPayloadCacheVersion);
    WriteStringVector(writer, textureSearchRoots);
    WriteMaterialDescription(writer, material.ToCacheDescription());
    WriteMaterialSource(writer, material);
    const std::string bytes = std::move(stream).str();
    const auto encoded = std::as_bytes(std::span(bytes));
    return { encoded.begin(), encoded.end() };
}

std::shared_ptr<Material> DecodeMaterial(std::span<const std::byte> bytes, bool loadTextures)
{
    BinaryReader reader(bytes);
    std::uint32_t version = 0;
    std::vector<std::string> textureSearchRoots;
    MaterialDescription desc{};
    std::optional<org::materials::skyrim::ShaderInputs> skyrimShader;
    if (!reader.Pod(version) || version != kPayloadCacheVersion || !ReadStringVector(reader, textureSearchRoots) || !ReadMaterialDescription(reader, desc, textureSearchRoots, loadTextures) ||
        !ReadMaterialSource(reader, skyrimShader, desc) || !reader.AtEnd()) {
        return nullptr;
    }
    return CreatePayloadMaterial(desc, skyrimShader);
}

std::optional<USDLoader::ImportedAssetPayload> TryLoadCachedImportedAsset(std::string cacheKey, const USDLoader::ImportSettings& settings, LoadTimingStats* stats)
{
    BT_ZONE_SCOPE("NifLoader::TryLoadCachedImportedAsset");
    ZoneText(cacheKey.data(), cacheKey.size());
    const auto probeBegin = std::chrono::steady_clock::now();
    const std::string normalizedCacheKey = NormalizeNifCacheKey(cacheKey);
    if (normalizedCacheKey.empty()) {
        if (stats) {
            stats->cacheProbeMs += ElapsedMs(probeBegin, std::chrono::steady_clock::now());
        }
        return std::nullopt;
    }
    const ObjectReyesConfig& objectReyesConfig = GetObjectReyesConfig();
    const bool objectReyesRequiresCurrentPayload =
        ObjectReyesConfigMayAffectCachedPayload(objectReyesConfig, normalizedCacheKey);
    const bool objectReyesRequiresRuntimeAtlas =
        ObjectReyesConfigHasRuntimeAtlasForNif(objectReyesConfig, normalizedCacheKey);

    const std::string pathHash = Hex64(Fnv1a64(normalizedCacheKey));
    std::vector<fs::path> candidates;
    {
        BT_ZONE_SCOPE("NifLoader::TryLoadCachedImportedAsset::FindCachedAssets");
        candidates = FindCachedAssets(pathHash);
    }
    TracyPlot("SARP.Import.NifMeta.CandidateCount", static_cast<int64_t>(candidates.size()));
    if (candidates.empty()) {
        spdlog::debug("nif_meta_cache=miss game='{}' path_hash='{}' reason='no nif metadata found'", normalizedCacheKey, pathHash);
        if (stats) {
            stats->cacheProbeMs += ElapsedMs(probeBegin, std::chrono::steady_clock::now());
        }
        return std::nullopt;
    }

    for (const auto& cachePath : candidates) {
        BT_ZONE_SCOPE("NifLoader::TryLoadCachedImportedAsset::ProbeCandidate");
        const std::string fileContentKey = ExtractContentHashFromFileName(cachePath);

        std::string loadedContentHash;
        if (auto payload = TryLoadPayloadCache(
                cachePath,
                normalizedCacheKey,
                pathHash,
                fileContentKey,
                settings.sourceVersion,
                settings.loadMaterialTextures,
                std::addressof(loadedContentHash),
                settings.loadPrototypeGeometry)) {
            if (!CachedContentHashMatchesNifTreeWindSettings(loadedContentHash, settings)) {
                continue;
            }
            if (objectReyesRequiresCurrentPayload &&
                !CachedContentHashMatchesObjectReyesConfig(loadedContentHash, objectReyesConfig)) {
                spdlog::debug(
                    "nif_meta_cache=skip_candidate game='{}' path='{}' content_hash='{}' reason='object Reyes config hash {} may affect payload'",
                    normalizedCacheKey,
                    org::PathText(cachePath),
                    loadedContentHash,
                    objectReyesConfig.contentHash);
                continue;
            }
            if (objectReyesRequiresRuntimeAtlas &&
                (!payload->objectReyesAtlasCacheIdentity || !payload->objectReyesAtlasCacheIdentity->IsComplete())) {
                spdlog::info(
                    "nif_meta_cache=skip_candidate game='{}' path='{}' content_hash='{}' reason='object Reyes payload lacks finalized atlas identity'",
                    normalizedCacheKey,
                    org::PathText(cachePath),
                    loadedContentHash);
                continue;
            }
            spdlog::debug(
                "nif_meta_cache=hit game='{}' path='{}' content_hash='{}'",
                normalizedCacheKey,
                org::PathText(cachePath),
                loadedContentHash);
            if (stats) {
                stats->cacheProbeMs += ElapsedMs(probeBegin, std::chrono::steady_clock::now());
                stats->cacheHit = true;
                stats->payloadCacheHit = true;
                stats->cachePath = cachePath;
                stats->contentHash = loadedContentHash;
                stats->sourceIdentifier = MakeStableSourceIdentifier(normalizedCacheKey, loadedContentHash);
            }
            return payload;
        }
    }

    if (stats) {
        stats->cacheProbeMs += ElapsedMs(probeBegin, std::chrono::steady_clock::now());
    }
    return std::nullopt;
}

std::optional<USDLoader::ImportedAssetPayload> LoadImportedAssetWithCacheKey(std::string filePath, std::string cacheKey, const USDLoader::ImportSettings& settings, LoadTimingStats* stats)
{
    ZoneScopedN("NifLoader::LoadImportedAssetWithCacheKey");
    ZoneText(cacheKey.empty() ? filePath.data() : cacheKey.data(), cacheKey.empty() ? filePath.size() : cacheKey.size());
    const std::string normalizedCacheKey = NormalizeNifCacheKey(cacheKey.empty() ? filePath : cacheKey);
    const std::string pathHash = Hex64(Fnv1a64(normalizedCacheKey));
    if (IsKnownNonRenderableNif(normalizedCacheKey)) {
        spdlog::info("Skipping known non-renderable NIF '{}'", normalizedCacheKey);
        return std::nullopt;
    }

    // Before the conversion reads the file: a file replaced meanwhile must not pass for the one converted here.
    const std::string sourceVersion = settings.sourceVersion.empty() ? MeasureSourceVersion(filePath) : settings.sourceVersion;

    std::string errorMessage;
    const auto brniflyBegin = std::chrono::steady_clock::now();
    BRNiflyClient::TimingStats brniflyTiming{};
    std::optional<BRNiflyClient::UsdAssetPackage> package;
    {
        ZoneScopedN("NifLoader::LoadImportedAssetWithCacheKey::BRNiflyConvertNifToUsd");
        ZoneText(normalizedCacheKey.data(), normalizedCacheKey.size());
        package = BRNiflyClient::ConvertNifToUsd(filePath, {}, &errorMessage, std::addressof(brniflyTiming));
    }
    if (stats) {
        stats->brniflyMs += ElapsedMs(brniflyBegin, std::chrono::steady_clock::now());
        stats->brniflyDescribeMs += brniflyTiming.describeServicesMs;
        stats->brniflyConvertMs += brniflyTiming.convertProcessMs;
        AccumulateBRNiflyChildTimingStats(*stats, brniflyTiming);
    }
    if (!package) {
        if (stats) {
            stats->importFailureReason = errorMessage;
        }
        if (errorMessage.find("No USD-representable data was emitted from the NIF") != std::string::npos) {
            spdlog::info("NIF import skipped for '{}': {}", filePath, errorMessage);
        }
        else {
            spdlog::error("NIF import failed for '{}': {}", filePath, errorMessage);
        }
        return std::nullopt;
    }

    for (const auto& diagnostic : package->diagnostics) {
        if (diagnostic.level == "warning") {
            spdlog::warn("BRNifly: {}", diagnostic.message);
        }
        else if (diagnostic.level == "error") {
            spdlog::error("BRNifly: {}", diagnostic.message);
        }
        else {
            spdlog::info("BRNifly: {}", diagnostic.message);
        }
    }

    const ObjectReyesConfig& objectReyesConfig = GetObjectReyesConfig();
    const bool objectReyesRequiresCurrentPayload =
        ObjectReyesConfigMayAffectCachedPayload(objectReyesConfig, normalizedCacheKey);
    const bool objectReyesRequiresRuntimeAtlas =
        ObjectReyesConfigHasRuntimeAtlasForNif(objectReyesConfig, normalizedCacheKey);
    const std::vector<std::string> textureSearchRoots =
        MergeTextureSearchRoots(package->textureSearchRoots, settings.additionalTextureSearchRoots);
    const std::string effectiveContentHash = package->contentHash + "_object_reyes_" +
        std::string(kObjectReyesConfigVersion) + "_" + objectReyesConfig.contentHash +
        "_texroots_" + TextureSearchRootsHash(textureSearchRoots) +
        NifTreeWindContentHashMarker(settings);
    const std::string stableSourceIdentifier = MakeStableSourceIdentifier(normalizedCacheKey, effectiveContentHash);
    const std::string sourceDirectory = fs::path(filePath).parent_path().string();
    auto options = MakeStageOptions(
        stableSourceIdentifier,
        sourceDirectory,
        textureSearchRoots,
        "brnifly_" + package->contentHash + ".usda",
        objectReyesConfig,
        normalizedCacheKey);
    const auto extractBegin = std::chrono::steady_clock::now();
    std::optional<USDLoader::ImportedAssetPayload> payload;
    USDLoader::ImportTimingStats usdTiming;
    {
        ZoneScopedN("NifLoader::LoadImportedAssetWithCacheKey::LoadUsdPayload");
        payload = USDLoader::LoadImportedAssetFromUsdBytes(package->rootLayerText, options, settings, &usdTiming);
    }
    if (stats) {
        const auto elapsed = ElapsedMs(extractBegin, std::chrono::steady_clock::now());
        stats->usdLoadMs += elapsed;
        stats->usdOpenMs += usdTiming.layerImportMs + usdTiming.stageOpenMs;
        stats->usdExtractMs += usdTiming.payloadParseMs;
        stats->meshBuildMs += usdTiming.meshPreprocessMs;
    }
    if (payload) {
		payload->cacheTextureSearchRoots = textureSearchRoots;
        payload->cacheSourceVersion = sourceVersion;
        if (objectReyesRequiresRuntimeAtlas) {
			payload->objectReyesAtlasCacheIdentity = br::import::ObjectReyesAtlasCacheIdentity{
				.schemaVersion = br::import::kObjectReyesAtlasCacheSchemaVersion,
				.canonicalNifPath = normalizedCacheKey,
				.nifContentHash = StableNifContentHashForObjectReyesAtlas(effectiveContentHash),
				.reyesConfigHash = objectReyesConfig.contentHash,
				.clodAssetSettingsHash = 0,
			};
        }
        else {
            payload->objectReyesAtlasCacheIdentity.reset();
        }
        {
            ZoneScopedN("NifLoader::LoadImportedAssetWithCacheKey::EnsurePayloadMaterialHashes");
            EnsurePayloadMaterialHashes(*payload);
        }
        const bool preBakeRequiresRecipePayload =
            objectReyesRequiresRuntimeAtlas &&
            settings.prepareObjectReyesAtlasRecipes;
        const fs::path finalizedCachePath = org::clod::CLodCache::GetCacheFilePathForSource(
            s2ws(MakeAssetFileName(normalizedCacheKey, pathHash, effectiveContentHash)),
            stableSourceIdentifier);
        const fs::path recipeCachePath = MakeObjectReyesRecipePayloadCachePath(finalizedCachePath);
        const fs::path cachePath = preBakeRequiresRecipePayload ? recipeCachePath : finalizedCachePath;
        const auto cacheWriteBegin = std::chrono::steady_clock::now();
        bool wrote = false;
        bool reusedExisting = false;
        bool preserveExistingFinalizedPayload = false;
        const bool payloadCacheable = payload->meshes.empty() == payload->parts.empty();
        if (!preBakeRequiresRecipePayload) {
            auto existingPayload = TryLoadPayloadCache(finalizedCachePath, normalizedCacheKey, pathHash, effectiveContentHash, {}, settings.loadMaterialTextures);
            if (existingPayload) {
                payload = std::move(existingPayload);
                // Made from another copy with this content: written again below under this copy's version, or every lookup would miss it.
                reusedExisting = payload->cacheSourceVersion == sourceVersion;
                payload->cacheSourceVersion = sourceVersion;
            }
            if (reusedExisting) {
                RegisterCachedAsset(pathHash, finalizedCachePath);
                spdlog::info(
                    "nif_meta_cache=existing game='{}' path='{}' content_hash='{}'",
                    normalizedCacheKey,
                    org::PathText(finalizedCachePath),
                    effectiveContentHash);
            }
        }
        if (!payloadCacheable) {
            spdlog::debug(
                "nif_meta_cache=skip_write game='{}' path='{}' content_hash='{}' reason='payload has meshes without parts or parts without meshes'",
                normalizedCacheKey,
                org::PathText(cachePath),
                effectiveContentHash);
        }
        else if (!reusedExisting && !preserveExistingFinalizedPayload) {
            wrote = WritePayloadCache(
                cachePath,
                normalizedCacheKey,
                pathHash,
                effectiveContentHash,
                textureSearchRoots,
                *payload);
            if (!wrote) {
                spdlog::warn(
                    "{} game='{}' path='{}' content_hash='{}' reason='payload write failed'",
                    preBakeRequiresRecipePayload ? "nif_meta_cache=write_object_reyes_recipe_failed" : "nif_meta_cache=write_failed",
                    normalizedCacheKey,
                    org::PathText(cachePath),
                    effectiveContentHash);
            }
        }
        if (stats) {
            stats->assetWriteMs += ElapsedMs(cacheWriteBegin, std::chrono::steady_clock::now());
            stats->payloadCacheHit = stats->payloadCacheHit || reusedExisting;
            stats->assetCacheWritten = wrote;
            stats->cachePath = cachePath;
            stats->sourceIdentifier = stableSourceIdentifier;
            stats->contentHash = effectiveContentHash;
        }
        if (wrote) {
            if (!preBakeRequiresRecipePayload) {
                RegisterCachedAsset(pathHash, cachePath);
            }
            spdlog::info(
                "{} game='{}' path='{}' content_hash='{}'",
                preBakeRequiresRecipePayload ? "nif_meta_cache=write_object_reyes_recipe" : "nif_meta_cache=write",
                normalizedCacheKey,
                org::PathText(cachePath),
                effectiveContentHash);
        }
    }
    return payload;
}

std::uint64_t ConverterFingerprint() { return br::generated::kNifConverterFingerprint; }

PreprocessResult PreprocessNifWithCacheKey(std::string filePath, std::string cacheKey, const USDLoader::ImportSettings& settings, LoadTimingStats* stats)
{
    PreprocessResult result{};
    LoadTimingStats localStats{};
    LoadTimingStats* timing = stats ? stats : std::addressof(localStats);

    const std::string normalizedCacheKey = NormalizeNifCacheKey(cacheKey.empty() ? filePath : cacheKey);
    if (normalizedCacheKey.empty()) {
        result.failureReason = "empty cache key";
        return result;
    }
    if (IsKnownNonRenderableNif(normalizedCacheKey)) {
        result.skipped = true;
        result.success = true;
        result.failureReason = "known non-renderable NIF";
        return result;
    }

    USDLoader::ImportSettings sourceSettings = settings;
    if (sourceSettings.sourceVersion.empty()) {
        sourceSettings.sourceVersion = MeasureSourceVersion(filePath);
    }
    auto payload = TryLoadCachedImportedAsset(normalizedCacheKey, sourceSettings, timing);
    if (!payload) {
        payload = LoadImportedAssetWithCacheKey(std::move(filePath), normalizedCacheKey, sourceSettings, timing);
    }

    result.cacheHit = timing->cacheHit;
    result.payloadCacheHit = timing->payloadCacheHit;
    result.assetCacheWritten = timing->assetCacheWritten;
    result.assetCachePath = timing->cachePath;
    result.sourceIdentifier = timing->sourceIdentifier;
    result.contentHash = timing->contentHash;

    if (!payload) {
        result.failureReason = timing->importFailureReason.empty() ?
            "NIF import/cache preprocessing failed" :
            timing->importFailureReason;
        if (result.failureReason.find("No USD-representable data was emitted from the NIF") != std::string::npos) {
            result.failureReason = "no renderable geometry: " + result.failureReason;
            result.skipped = true;
            result.success = true;
        }
        return result;
    }

    result.submeshes = payload->meshes.size();
    for (const auto& part : payload->parts) {
        for (const auto& mesh : part.meshes) {
			if (!mesh || !mesh->material) {
				continue;
			}
			PreprocessResult::MaterialMetadata metadata;
			metadata.description = mesh->material->ToCacheDescription();
			metadata.partName = part.name;
			metadata.skinnedShapeIndex = part.skinnedShapeIndex;
			auto clearTexture = [](TextureAndConstant& binding) {
				binding.texture.reset();
			};
			clearTexture(metadata.description.baseColor);
			clearTexture(metadata.description.metallic);
			clearTexture(metadata.description.roughness);
			clearTexture(metadata.description.emissive);
			clearTexture(metadata.description.opacity);
			clearTexture(metadata.description.aoMap);
			clearTexture(metadata.description.heightMap);
			clearTexture(metadata.description.normal);
			clearTexture(metadata.description.openPBRTextures.coatColor);
			clearTexture(metadata.description.openPBRTextures.coatWeight);
			clearTexture(metadata.description.openPBRTextures.coatRoughness);
			clearTexture(metadata.description.openPBRTextures.fuzzColor);
			clearTexture(metadata.description.openPBRTextures.fuzzWeight);
			clearTexture(metadata.description.openPBRTextures.fuzzRoughness);
			clearTexture(metadata.description.skyrimTextures.softLight);
			clearTexture(metadata.description.skyrimTextures.environmentMask);
			clearTexture(metadata.description.skyrimTextures.innerLayer);
			clearTexture(metadata.description.skyrimTextures.backlight);
			result.materials.push_back(std::move(metadata));
        }
    }
    result.success = true;
    return result;
}

bool FinalizeObjectReyesPayloadCache(
	const std::filesystem::path& cachePath,
	std::string cacheKey,
	std::string contentHash,
	std::uint64_t clodAssetSettingsHash,
	std::string* failureReason,
	std::string stagingContentHash)
{
	const std::string normalizedCacheKey = NormalizeNifCacheKey(cacheKey);
	const std::string pathHash = Hex64(Fnv1a64(normalizedCacheKey));
	if (normalizedCacheKey.empty() || contentHash.empty()) {
		if (failureReason) *failureReason = "incomplete finalization identity";
		return false;
	}
	if (stagingContentHash.empty()) {
		stagingContentHash = contentHash;
	}
	const fs::path finalizedCachePath = org::clod::CLodCache::GetCacheFilePathForSource(
		s2ws(MakeAssetFileName(normalizedCacheKey, pathHash, contentHash)),
		MakeStableSourceIdentifier(normalizedCacheKey, contentHash));
	fs::path stagingCachePath = cachePath;
	if (stagingCachePath.empty()) {
		stagingCachePath = finalizedCachePath;
	}
	auto payload = TryLoadPayloadCache(stagingCachePath, normalizedCacheKey, pathHash, stagingContentHash, {}, false);
	if (!payload) {
		if (failureReason) *failureReason = "staging payload could not be reopened";
		return false;
	}
	std::size_t atlasRecipeMeshCount = 0u;
	for (const auto& mesh : payload->meshes) {
		if (!mesh) {
			continue;
		}
		const auto& recipe = mesh->GetObjectReyesAtlasBakeData();
		if (!recipe) {
			continue;
		}
		++atlasRecipeMeshCount;
		if (recipe->atlasUvSetIndex >= recipe->uvSets.size()) {
			if (failureReason) {
				*failureReason = "staging payload atlas recipe references a missing UV set";
			}
			return false;
		}
		const org::clod::ClusterLODPrebuiltData prebuilt = mesh->GetClusterLODPrebuiltData();
		const std::string uvIdentityMarker =
			"#object_reyes_atlas_uv=" + std::to_string(recipe->atlasUvSetIndex);
		if (prebuilt.cacheSource.sourceIdentifier.find(uvIdentityMarker) == std::string::npos) {
			if (failureReason) {
				*failureReason = "staging payload CLod identity does not include its atlas UV set";
			}
			return false;
		}
		if (!PrebuiltContainsObjectReyesAtlasUvSet(prebuilt, recipe->atlasUvSetIndex)) {
			if (failureReason) {
				*failureReason = "staging payload CLod pages do not contain the required atlas UV set";
			}
			return false;
		}
	}
	if (atlasRecipeMeshCount == 0u) {
		if (failureReason) *failureReason = "staging payload contains no Object Reyes atlas recipe meshes";
		return false;
	}
	const ObjectReyesConfig& config = GetObjectReyesConfig();
	for (const auto& mesh : payload->meshes) {
		if (mesh) mesh->SetObjectReyesAtlasBakeData(nullptr);
	}
	payload->objectReyesAtlasCacheIdentity = br::import::ObjectReyesAtlasCacheIdentity{
		.schemaVersion = br::import::kObjectReyesAtlasCacheSchemaVersion,
		.canonicalNifPath = normalizedCacheKey,
		.nifContentHash = StableNifContentHashForObjectReyesAtlas(contentHash),
		.reyesConfigHash = config.contentHash,
		.clodAssetSettingsHash = clodAssetSettingsHash,
	};
	if (!WritePayloadCache(
		finalizedCachePath,
		normalizedCacheKey,
		pathHash,
		contentHash,
		payload->cacheTextureSearchRoots,
		*payload)) {
		if (failureReason) *failureReason = "final payload write failed";
		return false;
	}
	RegisterCachedAsset(pathHash, finalizedCachePath);
	spdlog::info(
		"nif_meta_cache=finalized game='{}' path='{}' content_hash='{}' clod_settings=0x{:016x}",
		normalizedCacheKey,
		org::PathText(finalizedCachePath),
		contentHash,
		clodAssetSettingsHash);
	if (stagingCachePath != finalizedCachePath) {
		std::error_code ec;
		GetRetainedCacheFiles().Forget(stagingCachePath);
		fs::remove(stagingCachePath, ec);
		if (ec) {
			spdlog::warn(
				"nif_meta_cache=recipe_cleanup_failed game='{}' path='{}' reason='{}'",
				normalizedCacheKey,
				org::PathText(stagingCachePath),
				ec.message());
		}
	}
	return true;
}

void SetMemoizeCachedTexturePaths(bool enabled)
{
    g_memoizeCachedTexturePaths.store(enabled, std::memory_order_relaxed);
}

void SetRetainCachedPayloadFiles(bool enabled)
{
    GetRetainedCacheFiles().SetEnabled(enabled);
}

} // namespace NifLoader
