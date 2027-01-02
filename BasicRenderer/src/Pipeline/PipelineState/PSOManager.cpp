#include "Pipeline/PipelineState/PSOManager.h"
#include <OpenRenderGraph/Runtime.h>
#include "Pipeline/PipelineState/PipelineLibrary.h"
#include <format>
#include <variant>
#include "Runtime/Settings/RendererSettingsHelpers.h"
#include <ORGModuleServices/CompileFlightRegistry.h>
#include <ORGModuleServices/PathText.h>

#include <algorithm>
#include <numeric>
#include <thread>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <fstream>
#include <iterator>
#include <filesystem>
#include <iomanip>
#include <sstream>
#include <spdlog/spdlog.h>
#include <ORGModuleServices/Programs/ShaderIncludePrefixes.h>
#include <ORGModuleServices/ShaderSlots/ShaderSlots.h>

#include "Pipeline/ShaderCompilation/DxcScalableMalloc.h"
#include "Pipeline/ShaderCompilation/RendererShaderStore.h"
#include <ORGModuleServices/ShaderReflection.h>
#include "Utilities/Utilities.h"
#include "Utilities/HashMix.h"
#include "Runtime/Device/DeviceManager.h"
#include "Runtime/Device/DescriptorHeapManager.h"
#include "BasicRenderer/Assets/TechniqueDescriptor.h"
#include "BasicRenderer/Extensions/RenderContext.h"
#include "Render/ShaderAPI.h"
#include "BasicRenderer/Pipeline/ShaderVariantRequestService.h"

#pragma comment(lib, "dxcompiler.lib")

#define WRITE_DEBUG_FILES BUILD_TYPE == BUILD_TYPE_DEBUG || BUILD_TYPE == BUILD_TYPE_RELEASE_DEBUG

namespace {
    // Bump this whenever the shader compiler argument set changes in a way that affects
    // the generated shader bytecode container, especially debug payload availability.
    constexpr uint64_t kShaderCompilerArgumentFingerprint = 6u;
    // The same, for arguments only SPIR-V receives. A change here leaves cached DXIL valid.
    constexpr uint64_t kSpirvCompilerArgumentFingerprint = 1u;

    // Set while a reload or a live recompile builds. The store validates every artifact against the files it read, so
    // a reload needs no bypass: it only starts a new generation, so edited files are read again. A reload with
    // BR_SHADER_DUMP_DIR set compiles past the store, since a dump needs a compile.
    thread_local bool g_shaderReload = false;

    // BR_SHADER_DUMP_DIR: every compile writes the source DXC compiled (preprocessed and BRSL-rewritten,
    // so self-contained), its arguments and, for DXIL, the disassembly. A pso.recompile compiles past the
    // shader store while this is set, so hot-reloading a pipeline dumps it. scripts/dxil_stats.py summarizes a dump.
    const std::filesystem::path* ShaderDumpDirectory()
    {
        static const std::optional<std::filesystem::path> directory = []() -> std::optional<std::filesystem::path> {
            const char* value = std::getenv("BR_SHADER_DUMP_DIR");
            if (!value || value[0] == '\0') {
                return std::nullopt;
            }
            std::error_code error;
            std::filesystem::create_directories(value, error);
            return std::filesystem::path(value);
        }();
        return directory ? &*directory : nullptr;
    }

    // A pipeline whose defines name BR_SHADER_OMIT_DEBUG_INFO compiles without embedded debug info, even where every other
    // shader keeps it (RelWithDebInfo). Debug info is about a third of a compile (Materials_Cutover.md stage 5b, P3). The
    // define is part of the store key, so a build with and without it never share an artifact.
    bool OmitsDebugInfo(const std::vector<DxcDefine>& defines)
    {
        for (const auto& define : defines) {
            if (define.Name && std::wstring_view(define.Name) == L"BR_SHADER_OMIT_DEBUG_INFO") return true;
        }
        return false;
    }

    // BRSL's scan options: the slot scanner (ORGModuleServices::ShaderSlots) with Builtin:: as the prefix no symbolic name may
    // keep after the rewrite, and the ResourceDescriptorIndexN tokens cbuffers.hlsli declares.
    const org::services::slots::ScanOptions& BrslScanOptions()
    {
        static const org::services::slots::ScanOptions options{ { "Builtin::", "CLod::", "Vsm::", "CLodRt::", "CLodIn::", "VsmIn::", "Oit::", "OitIn::", "Cortao::", "Stochastic::", "StochasticIn::", "Terrain::", "Materials::" } };
        return options;
    }

    void NoteIncludePrefixes(const std::filesystem::path& path, std::span<const std::filesystem::path> bases,
        const std::vector<org::services::ShaderIncludePrefix>& prefixes, org::services::ShaderIncludeTracker& includes)
    {
        for (const std::string& fact : org::services::ShaderIncludePrefixFacts(path, bases))
            includes.NoteFact(fact, org::services::ShaderIncludePrefixFact(fact, prefixes, br::shaderstore::SourceRoot()));
    }

    // The include folders DXC joins an include's text to, plus the source root relative includes resolve against: an include
    // below one of them that starts with a virtual prefix (br::RegisterShaderIncludePrefix) reads the prefix's folder.
    // What decides that, which prefixes start with the path's first folder, is noted for the store's record of the shader.
    std::optional<std::filesystem::path> RedirectThroughIncludePrefixes(
        const std::filesystem::path& path,
        const std::vector<org::services::ShaderIncludePrefix>& prefixes,
        org::services::ShaderIncludeTracker& includes)
    {
        if (prefixes.empty()) return std::nullopt;
        const std::filesystem::path& root = br::shaderstore::SourceRoot();
        const std::filesystem::path bases[] = { root, root / L"shaders", root / L"shaders" / L"include" };
        NoteIncludePrefixes(path, bases, prefixes, includes);
        return org::services::RedirectShaderInclude(path, bases, prefixes);
    }

    // BRSL resource arguments must be valid HLSL-like identifiers, but some
    // renderer-neutral graph resources intentionally use URI-style public
    // names. Translate those shader-facing aliases before descriptor lookup.
    // Keep this normalization on cache reads as well: cached artifacts retain
    // the original BRSL identifiers in their PipelineResources metadata.
    org::ResourceIdentifier ResolveRuntimeResourceIdentifier(std::string_view identifier)
    {
        struct Alias {
            std::string_view shaderIdentifier;
            std::string_view runtimeIdentifier;
        };
        static constexpr Alias aliases[] = {
            { "Builtin::Surface::BaseColorOpacity", "sarp.surface.base-color-opacity" },
            { "Builtin::Surface::NormalRoughness", "sarp.surface.normal-roughness" },
            { "Builtin::Surface::SpecularAo", "sarp.surface.specular-ao" },
            { "Builtin::Surface::Emissive", "sarp.surface.emissive" },
            { "Builtin::Surface::Motion", "sarp.surface.motion" },
            { "Builtin::Surface::DeviceDepth", "sarp.surface.device-depth" },
            { "Builtin::Surface::Identity", "sarp.surface.identity" },
            { "Builtin::Surface::SlabHeader", "br.surface.slab-header" },
            { "Builtin::Surface::RecordOffset", "materials.surface.record-offset" },
            { "Builtin::Surface::RecordPool", "materials.surface.record-pool" },
            { "Builtin::Surface::RecordCursor", "materials.surface.record-cursor" },
            { "Builtin::Surface::Records", "sarp.surface.records" },
        };
        for (const Alias& alias : aliases) {
            if (identifier == alias.shaderIdentifier) {
                return org::ResourceIdentifier{ alias.runtimeIdentifier };
            }
        }
        return org::ResourceIdentifier{ identifier };
    }

    void NormalizeRuntimeResourceIdentifiers(org::PipelineResources& resources)
    {
        const auto normalize = [](std::vector<org::ResourceIdentifier>& identifiers) {
            for (org::ResourceIdentifier& identifier : identifiers) {
                identifier = ResolveRuntimeResourceIdentifier(identifier.name);
            }
        };
        normalize(resources.mandatoryResourceDescriptorSlots);
        normalize(resources.optionalResourceDescriptorSlots);
    }

    // A reload (pso.recompile, a global rebuild): later requests read the source files again.
    class ScopedShaderReload {
    public:
        ScopedShaderReload()
            : m_previous(g_shaderReload) {
            g_shaderReload = true;
            br::shaderstore::BeginGeneration();
        }

        ~ScopedShaderReload() {
            g_shaderReload = m_previous;
        }

    private:
        bool m_previous;
    };
}

namespace {
uint8_t GetShaderStoreFormat(rhi::Backend backend)
{
    return backend == rhi::Backend::Vulkan
        ? br::shaderstore::kFormatBundleSpirv
        : br::shaderstore::kFormatBundleDxil;
}

constexpr std::wstring_view kValidationSkipEntryPoints[] = {
    L"ClusterLODBucketMSMain",
};

bool ShouldSkipValidationForEntryPoint(std::wstring_view entryPoint)
{
    for (std::wstring_view skippedEntryPoint : kValidationSkipEntryPoints) {
        if (skippedEntryPoint == entryPoint) {
            return true;
        }
    }

    return false;
}

uint64_t HashBytesStable(const void* data, size_t size)
{
    const uint64_t kOffset = 14695981039346656037ull;
    const uint64_t kPrime = 1099511628211ull;
    uint64_t hash = kOffset;
    const uint8_t* bytes = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < size; ++i) {
        hash ^= bytes[i];
        hash *= kPrime;
    }
    hash ^= static_cast<uint64_t>(size);
    hash *= kPrime;
    return hash;
}

uint64_t HashStringStable(std::string_view value)
{
    return HashBytesStable(value.data(), value.size());
}

// One compile in flight per variant: a second request for it waits, then finds the stored artifact.
struct ShaderStoreHashKey {
    size_t operator()(const org::services::ShaderStoreHash& key) const noexcept {
        return static_cast<size_t>(key.low ^ (key.high * 0x9E3779B97F4A7C15ull));
    }
};

using ShaderCompileFlightRegistry = org::services::CompileFlightRegistry<org::services::ShaderStoreHash, ShaderStoreHashKey>;

ShaderCompileFlightRegistry& GetShaderCompileFlightRegistry()
{
    static ShaderCompileFlightRegistry registry;
    return registry;
}

class ShaderCompileFlightScope {
public:
    explicit ShaderCompileFlightScope(org::services::ShaderStoreHash key)
        : m_key(key)
    {
    }

    ~ShaderCompileFlightScope()
    {
        GetShaderCompileFlightRegistry().Complete(m_key);
    }

    ShaderCompileFlightScope(const ShaderCompileFlightScope&) = delete;
    ShaderCompileFlightScope& operator=(const ShaderCompileFlightScope&) = delete;

private:
    org::services::ShaderStoreHash m_key;
};

//void LogFailedShaderSource(
//    const std::wstring& filename,
//    const std::wstring& entryPoint,
//    const std::wstring& target,
//    const DxcBuffer& sourceBuffer)
//{
//    if (sourceBuffer.Ptr == nullptr || sourceBuffer.Size == 0) {
//        return;
//    }
//
//    const char* source = static_cast<const char*>(sourceBuffer.Ptr);
//    const size_t sourceSize = GetNormalizedShaderSourceSize(source, sourceBuffer.Size);
//    spdlog::error(
//        "DXC input dump for failed compile file='{}' entry='{}' target='{}':\n{}",
//        ws2s(filename),
//        ws2s(entryPoint),
//        ws2s(target),
//        std::string(source, sourceSize));
//}

bool CreateBlobFromBytes(
    IDxcUtils* utils,
    const std::vector<std::byte>& bytes,
    Microsoft::WRL::ComPtr<ID3DBlob>& outBlob)
{
    if (!utils) {
        return false;
    }

    ComPtr<IDxcBlobEncoding> blobEncoding;
    HRESULT hr = utils->CreateBlob(
        bytes.empty() ? nullptr : bytes.data(),
        static_cast<UINT32>(bytes.size()),
        0,
        blobEncoding.GetAddressOf());
    if (FAILED(hr) || !blobEncoding) {
        return false;
    }

    outBlob.Attach(reinterpret_cast<ID3DBlob*>(blobEncoding.Detach()));
    return true;
}

std::vector<std::byte> CopyBlobBytes(ID3DBlob* blob)
{
    if (!blob) {
        return {};
    }
    const std::byte* begin = static_cast<const std::byte*>(blob->GetBufferPointer());
    return std::vector<std::byte>(begin, begin + blob->GetBufferSize());
}

template <typename TCache, typename TKey, typename TFactory>
const br::PipelineState& GetOrCreatePipelineState(
    TCache& cache,
    const TKey& key,
    TFactory&& factory)
{
    auto it = cache.find(key);
    if (it == cache.end()) {
        it = cache.emplace(key, factory()).first;
    }
    return it->second;
}

// Per-frame lookups take the shared lock; only a miss creates under the
// exclusive lock. Node-based caches keep element references stable.
template <typename TCache, typename TKey, typename TFactory>
const br::PipelineState& FindOrCreatePipelineState(
    std::shared_mutex& mutex,
    TCache& cache,
    const TKey& key,
    TFactory&& factory)
{
    {
        std::shared_lock lock(mutex);
        auto it = cache.find(key);
        if (it != cache.end()) return it->second;
    }
    std::scoped_lock lock(mutex);
    return GetOrCreatePipelineState(cache, key, std::forward<TFactory>(factory));
}

ShaderBundle MakeShaderBundle(const br::shaderstore::BundleArtifact& artifact, IDxcUtils* utils)
{
    ShaderBundle bundle;
    for (const std::string& id : artifact.mandatoryIds) {
        bundle.resourceDescriptorSlots.mandatoryResourceDescriptorSlots.push_back(ResolveRuntimeResourceIdentifier(id));
    }
    for (const std::string& id : artifact.optionalIds) {
        bundle.resourceDescriptorSlots.optionalResourceDescriptorSlots.push_back(ResolveRuntimeResourceIdentifier(id));
    }
    bundle.resourceIDsHash = artifact.resourceIdsHash;
    for (const auto& stage : artifact.stages) {
        Microsoft::WRL::ComPtr<ID3DBlob> blob;
        if (!CreateBlobFromBytes(utils, stage.bytecode, blob)) {
            throw std::runtime_error("Shader store: could not create a blob for stored bytecode");
        }
        switch (stage.kind) {
        case br::shaderstore::StageKind::Vertex: bundle.vertexShader = std::move(blob); break;
        case br::shaderstore::StageKind::Pixel: bundle.pixelShader = std::move(blob); break;
        case br::shaderstore::StageKind::Amplification: bundle.amplificationShader = std::move(blob); break;
        case br::shaderstore::StageKind::Mesh: bundle.meshShader = std::move(blob); break;
        case br::shaderstore::StageKind::Compute: bundle.computeShader = std::move(blob); break;
        case br::shaderstore::StageKind::Library:
            throw std::runtime_error("Shader store: a library artifact answered a bundle request");
        }
    }
    return bundle;
}

// Reads includes through the store, so every path DXC asks for is recorded, including those that do not exist: adding
// such a file later can change what an include finds. DXC tries the including file's folder, then each -I folder.
class StoreIncludeHandler final : public IDxcIncludeHandler {
public:
    StoreIncludeHandler(IDxcUtils& utils, org::services::ShaderIncludeTracker& includes)
        : m_utils(utils), m_includes(includes), m_prefixes(org::services::ShaderIncludePrefixes()) {}
    virtual ~StoreIncludeHandler() = default;
    // Lives on the stack for one DXC call.
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** object) override {
        if (!object) return E_POINTER;
        if (id == __uuidof(IDxcIncludeHandler) || id == __uuidof(IUnknown)) {
            *object = static_cast<IDxcIncludeHandler*>(this);
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE LoadSource(LPCWSTR fileName, IDxcBlob** source) override {
        if (!source) return E_POINTER;
        *source = nullptr;
        std::filesystem::path path(fileName);
        // Generated code (br::shaderstore::SetGeneratedSource) is found by file name in any folder, without a dependency:
        // the request's defines name it, hash included.
        if (const auto generated = br::shaderstore::GeneratedSource(org::PathText(path.filename()))) {
            ComPtr<IDxcBlobEncoding> blob;
            const HRESULT result = m_utils.CreateBlob(generated->data(), static_cast<UINT32>(generated->size()), CP_UTF8, &blob);
            if (FAILED(result)) return result;
            m_generated.push_back(generated);
            *source = blob.Detach();
            return S_OK;
        }
        // Relative to the folder the shader paths are relative to, not to whatever the working directory is.
        if (path.is_relative()) path = br::shaderstore::SourceRoot() / path;
        // A virtual prefix reads its folder instead; the store records the file actually read, so editing it invalidates.
        if (auto redirected = RedirectThroughIncludePrefixes(path, m_prefixes, m_includes)) path = std::move(*redirected);
        const std::string* bytes = m_includes.Open(path);
        if (!bytes) return E_FAIL;
        std::string_view text(*bytes);
        if (text.size() >= 3 && std::memcmp(text.data(), "\xEF\xBB\xBF", 3) == 0) text.remove_prefix(3);
        ComPtr<IDxcBlobEncoding> blob;
        const HRESULT result = m_utils.CreateBlob(text.data(), static_cast<UINT32>(text.size()), CP_UTF8, &blob);
        if (FAILED(result)) return result;
        *source = blob.Detach();
        return S_OK;
    }

private:
    IDxcUtils& m_utils;
    org::services::ShaderIncludeTracker& m_includes;
    std::vector<org::services::ShaderIncludePrefix> m_prefixes; // the table when the DXC call started
    std::vector<std::shared_ptr<const std::string>> m_generated; // kept alive for the DXC call
};

// Reads files without recording them, for a compile that bypasses the store.
class DirectIncludes final : public org::services::ShaderIncludeTracker {
public:
    const std::string* Open(const std::filesystem::path& path) override {
        const auto key = path.lexically_normal().wstring();
        if (const auto found = m_files.find(key); found != m_files.end()) return found->second.get();
        std::ifstream input(path, std::ios::binary);
        std::unique_ptr<std::string> bytes;
        if (input) bytes = std::make_unique<std::string>((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
        return m_files.emplace(key, std::move(bytes)).first->second.get();
    }

private:
    std::unordered_map<std::wstring, std::unique_ptr<std::string>> m_files;
};

std::string StoreSourcePath(const std::wstring& filename)
{
    std::string path = ws2s(std::filesystem::path(filename).lexically_normal().generic_wstring());
    std::ranges::transform(path, path.begin(), [](unsigned char c) { return static_cast<char>(c < 0x80 ? std::tolower(c) : c); });
    return path;
}

} // namespace

// What the store runs when no stored artifact is valid: DXC preprocessing with every file read through the store, the
// BRSL resource rewrite, then DXC. The text the store keys an artifact on is the rewritten source of every stage and
// the resource slots they share, so two requests share an artifact exactly when DXC would compile the same text.
class PSOManagerShaderBuild final : public org::services::ShaderVariantBuild {
public:
    struct Slot {
        br::shaderstore::StageKind kind;
        ShaderInfo info;
        std::string finalSource;
    };

    PSOManagerShaderBuild(PSOManager& manager, std::vector<Slot> slots, const std::vector<DxcDefine>& defines, bool emitSpirv, bool library,
        std::shared_ptr<const ShaderLibrarySlots> fixedSlots = {}, std::vector<std::string> roots = {})
        : m_manager(manager), m_slots(std::move(slots)), m_defines(defines), m_emitSpirv(emitSpirv), m_library(library),
          m_fixedSlots(std::move(fixedSlots)), m_roots(std::move(roots)) {}

    // What the diagnostics call the shader. Empty (the default): a compile logs no start.
    void SetLabel(std::string label) { m_label = std::move(label); }

    org::services::ShaderPreprocessOutput Preprocess(const std::string*, org::services::ShaderIncludeTracker& includes) override {
        org::services::ShaderPreprocessOutput output;
        try {
            m_artifact = {};
            if (m_library) PreprocessLibrary(includes);
            else PreprocessBundle(includes);
            output.text = KeyText();
            output.succeeded = true;
        } catch (const std::bad_alloc&) {
            output.transientFailure = true;
            output.diagnostics = "out of memory while preprocessing";
        } catch (const std::exception& error) {
            output.diagnostics = error.what();
        }
        return output;
    }

    org::services::ShaderCompileOutput Compile(const std::string*, const org::services::ShaderPreprocessOutput&, org::services::ShaderIncludeTracker&) override {
        // Resolve's caller logs the end ("compiled in", "failed in"). A compile can take minutes: SARP's scripts/materials_gate.py
        // tells a launch that compiles from one that hangs by the two lines.
        if (!m_label.empty() && br::shaderstore::DiagnosticsEnabled()) spdlog::info("Shader store {}: compiling", m_label);
        org::services::ShaderCompileOutput output;
        try {
            m_artifact.stages.clear();
            for (const Slot& slot : m_slots) {
                const DxcBuffer buffer{ slot.finalSource.data(), slot.finalSource.size(), 0 };
                Microsoft::WRL::ComPtr<ID3DBlob> blob;
                m_manager.CompileShader(slot.info.filename, slot.info.entryPoint, slot.info.target, buffer, m_defines, m_emitSpirv, blob);
                m_artifact.stages.push_back({ slot.kind, CopyBlobBytes(blob.Get()) });
            }
            output.binary = br::shaderstore::EncodeBundle(m_artifact);
            output.succeeded = true;
        } catch (const std::bad_alloc&) {
            output.transientFailure = true;
            output.diagnostics = "out of memory while compiling";
        } catch (const std::exception& error) {
            output.diagnostics = error.what();
        }
        return output;
    }

private:
    void PreprocessBundle(org::services::ShaderIncludeTracker& includes) {
        std::vector<Microsoft::WRL::ComPtr<ID3DBlob>> preprocessed;
        std::vector<org::services::slots::PreparedShaderSource> prepared;
        std::unordered_set<std::string> usedMandatoryIDs;
        std::unordered_set<std::string> usedOptionalIDs;
        for (const Slot& slot : m_slots) {
            auto& blob = preprocessed.emplace_back(m_manager.PreprocessShaderSource(
                slot.info.filename, slot.info.entryPoint, slot.info.target, m_defines, m_emitSpirv, includes));
            const std::string_view text(static_cast<const char*>(blob->GetBufferPointer()), blob->GetBufferSize());
            auto& source = prepared.emplace_back(org::services::slots::PrepareShaderSourceForEntryPoint(text, ws2s(slot.info.entryPoint)));
            usedMandatoryIDs.insert(source.mandatoryIDs.begin(), source.mandatoryIDs.end());
            usedOptionalIDs.insert(source.optionalIDs.begin(), source.optionalIDs.end());
        }

        // A resource referenced through both mandatory and optional code paths is
        // mandatory for the combined pipeline. Keep one canonical root-constant
        // slot; otherwise the optional replacement overwrites the shader macro
        // while both entries remain in the CPU binding array.
        for (const auto& mandatoryID : usedMandatoryIDs) {
            usedOptionalIDs.erase(mandatoryID);
        }
        m_artifact.mandatoryIds.assign(usedMandatoryIDs.begin(), usedMandatoryIDs.end());
        m_artifact.optionalIds.assign(usedOptionalIDs.begin(), usedOptionalIDs.end());
        std::sort(m_artifact.mandatoryIds.begin(), m_artifact.mandatoryIds.end());
        std::sort(m_artifact.optionalIds.begin(), m_artifact.optionalIds.end());

        const size_t descriptorSlotCount = m_artifact.mandatoryIds.size() + m_artifact.optionalIds.size();
        if (descriptorSlotCount > org::shaderapi::kNumResourceDescriptorIndicesRootConstants) {
            throw std::runtime_error(
                "Shader preprocessing requires " + std::to_string(descriptorSlotCount) +
                " descriptor index root constants, but only " +
                std::to_string(org::shaderapi::kNumResourceDescriptorIndicesRootConstants) +
                " are available.");
        }

        const std::unordered_map<std::string, std::string> replacementMap =
            org::services::slots::BuildReplacementMap(m_artifact.mandatoryIds, m_artifact.optionalIds, BrslScanOptions());

        for (size_t index = 0; index < m_slots.size(); ++index) {
            Slot& slot = m_slots[index];
            slot.finalSource = org::services::slots::FinalizePreparedShaderSource(prepared[index], replacementMap, BrslScanOptions());
            if (prepared[index].diagnostics.usedFallbackRewrite) {
                spdlog::warn(
                    "Shader preprocess fallback used for {} ({}): {}",
                    ws2s(slot.info.entryPoint),
                    ws2s(slot.info.filename),
                    org::services::slots::FormatShaderPreprocessDiagnostics(prepared[index].diagnostics));
            }
            if (slot.finalSource.empty()) {
                slot.finalSource.assign(static_cast<const char*>(preprocessed[index]->GetBufferPointer()), preprocessed[index]->GetBufferSize());
            }
        }

        std::vector<std::string> combinedIds = m_artifact.mandatoryIds;
        combinedIds.insert(combinedIds.end(), m_artifact.optionalIds.begin(), m_artifact.optionalIds.end());
        m_artifact.resourceIdsHash = org::services::slots::HashSlotList(combinedIds);
    }

    void PreprocessLibrary(org::services::ShaderIncludeTracker& includes) {
        Slot& slot = m_slots.front();
        const auto blob = m_manager.PreprocessShaderSource(slot.info.filename, L"", slot.info.target, m_defines, m_emitSpirv, includes);
        const std::string_view text(static_cast<const char*>(blob->GetBufferPointer()), blob->GetBufferSize());
        if (m_fixedSlots) {
            PreprocessFixedSlotLibrary(slot, text);
            return;
        }
        org::services::slots::PreprocessedLibraryResult libPP = org::services::slots::PreprocessShaderLibrary(text, BrslScanOptions());
        if (libPP.diagnostics.usedFallbackRewrite) {
            spdlog::warn(
                "Shader preprocess fallback used for library {}: {}",
                ws2s(slot.info.filename),
                org::services::slots::FormatShaderPreprocessDiagnostics(libPP.diagnostics));
        }
        const size_t descriptorSlotCount = libPP.mandatoryIDs.size() + libPP.optionalIDs.size();
        if (descriptorSlotCount > org::shaderapi::kNumResourceDescriptorIndicesRootConstants) {
            throw std::runtime_error(
                "Shader library preprocessing requires " + std::to_string(descriptorSlotCount) +
                " descriptor index root constants, but only " +
                std::to_string(org::shaderapi::kNumResourceDescriptorIndicesRootConstants) +
                " are available.");
        }
        slot.finalSource = std::move(libPP.finalSource);
        m_artifact.mandatoryIds = std::move(libPP.mandatoryIDs);
        m_artifact.optionalIds = std::move(libPP.optionalIDs);
        m_artifact.resourceIdsHash = libPP.resourceIDsHash;
    }

    // Everything the stored artifact holds, as text: each stage's rewritten source and the slots they share.
    std::string KeyText() const {
        std::string text;
        for (const Slot& slot : m_slots) {
            text += "#brsl-stage " + std::to_string(static_cast<unsigned>(slot.kind)) + " " + ws2s(slot.info.entryPoint) + " " + ws2s(slot.info.target) + "\n";
            text += slot.finalSource;
            text += "\n";
        }
        text += "#brsl-mandatory";
        for (const std::string& id : m_artifact.mandatoryIds) text += " " + id;
        text += "\n#brsl-optional";
        for (const std::string& id : m_artifact.optionalIds) text += " " + id;
        text += "\n#brsl-ids " + std::to_string(m_artifact.resourceIdsHash) + "\n";
        return text;
    }

    // A library on another's slots (ShaderLibraryInfo::fixedSlots): pruned from its roots, its names numbered by the fixed list.
    void PreprocessFixedSlotLibrary(Slot& slot, std::string_view text) {
        org::services::slots::PreparedShaderSource prepared = org::services::slots::PrepareShaderSourceForRoots(text, m_roots);
        std::vector<std::string> outside;
        const auto listed = [this](const std::string& id) {
            return std::ranges::find(m_fixedSlots->mandatory, id) != m_fixedSlots->mandatory.end()
                || std::ranges::find(m_fixedSlots->optional, id) != m_fixedSlots->optional.end();
        };
        for (const auto* ids : { &prepared.mandatoryIDs, &prepared.optionalIDs }) {
            for (const std::string& id : *ids) {
                if (!listed(id)) outside.push_back(id);
            }
        }
        if (!outside.empty()) {
            std::string names;
            for (const std::string& id : outside) names += (names.empty() ? "" : ", ") + id;
            throw std::runtime_error("Shader library " + ws2s(slot.info.filename) + " uses descriptor slots its state object's slot list lacks: " + names);
        }
        const auto replacementMap = org::services::slots::BuildReplacementMap(m_fixedSlots->mandatory, m_fixedSlots->optional, BrslScanOptions());
        slot.finalSource = org::services::slots::FinalizePreparedShaderSource(prepared, replacementMap, BrslScanOptions());
        m_artifact.mandatoryIds = m_fixedSlots->mandatory;
        m_artifact.optionalIds = m_fixedSlots->optional;
        std::vector<std::string> combined = m_artifact.mandatoryIds;
        combined.insert(combined.end(), m_artifact.optionalIds.begin(), m_artifact.optionalIds.end());
        m_artifact.resourceIdsHash = org::services::slots::HashSlotList(combined);
    }

    PSOManager& m_manager;
    std::vector<Slot> m_slots;
    const std::vector<DxcDefine>& m_defines;
    bool m_emitSpirv;
    bool m_library;
    std::shared_ptr<const ShaderLibrarySlots> m_fixedSlots;
    std::vector<std::string> m_roots;
    std::string m_label;
    br::shaderstore::BundleArtifact m_artifact;
};

namespace {

struct ShaderStoreKeys {
    org::services::ShaderStoreHash variant;
    org::services::ShaderStoreHash config;
    // The request's recipe. The store checks it as the variant's root; every real source file is a dependency.
    std::string recipe;
    std::string label;
};

// The variant key is everything that names the request: the BRSL rewrite's version, DXC's arguments and identity, the
// stages and the defines in order. Include folders are left out: they are absolute, and the dependency record covers
// what they found. The config key is what two requests must share to share an artifact, once their texts match.
ShaderStoreKeys MakeShaderStoreKeys(
    const std::vector<PSOManagerShaderBuild::Slot>& slots,
    const std::vector<DxcDefine>& defines,
    uint8_t format,
    bool library,
    bool requestDebugInfo,
    bool requestWarningsAsErrors)
{
    org::services::ShaderKeyBuilder config;
    config.Add(std::string_view("BasicRenderer.BRSL"))
        .Add(static_cast<uint64_t>(br::shaderstore::kBundleLayoutVersion))
        .Add(kShaderCompilerArgumentFingerprint)
        .Add(format == br::shaderstore::kFormatBundleSpirv ? kSpirvCompilerArgumentFingerprint : uint64_t{ 0 })
        .Add(br::shaderstore::CompilerIdentity())
        .Add(static_cast<uint64_t>(format))
#if WRITE_DEBUG_FILES
        .Add(uint64_t{ 1 })
#else
        .Add(uint64_t{ 0 })
#endif
        .Add(uint64_t{ 1 }) // warnings-as-errors is always on in the DXC path
        .Add(static_cast<uint64_t>(library));
    for (const auto& slot : slots) {
        config.Add(static_cast<uint64_t>(slot.kind)).Add(std::wstring_view(slot.info.entryPoint)).Add(std::wstring_view(slot.info.target))
            .Add(static_cast<uint64_t>(ShouldSkipValidationForEntryPoint(slot.info.entryPoint)));
    }

    ShaderStoreKeys keys;
    keys.config = config.Finish();
    std::string& recipe = keys.recipe;
    for (const auto& slot : slots) {
        recipe += std::to_string(static_cast<unsigned>(slot.kind)) + "\x1f" + StoreSourcePath(slot.info.filename) + "\x1f" +
            ws2s(slot.info.entryPoint) + "\x1f" + ws2s(slot.info.target) + "\n";
    }
    for (const auto& define : defines) {
        recipe += "-D" + ws2s(define.Name ? define.Name : L"") + "\x1f" + ws2s(define.Value ? define.Value : L"") + "\n";
    }
    org::services::ShaderKeyBuilder variant;
    variant.Add(keys.config)
        .Add(static_cast<uint64_t>(org::services::slots::kSlotScanVersion))
        .Add(static_cast<uint64_t>(requestDebugInfo))
        .Add(static_cast<uint64_t>(requestWarningsAsErrors))
        .Add(std::string_view(recipe));
    // The include prefixes are facts of the variant's record (NoteIncludePrefixes), so a request is not keyed by the ones its
    // includes do not start with.
    if (!org::services::ShaderIncludePrefixes().empty()) variant.Add(std::string_view("include-prefixes-are-facts"));
    keys.variant = variant.Finish();

    const auto& first = slots.front().info;
    keys.label = ws2s(first.filename) + (first.entryPoint.empty() ? std::string{} : ":" + ws2s(first.entryPoint));
    if (slots.size() > 1) keys.label += " (+" + std::to_string(slots.size() - 1) + " stages)";
    return keys;
}

// A bundle's stages in the order they were always preprocessed and compiled in, which its store key holds.
std::vector<PSOManagerShaderBuild::Slot> BundleStoreSlots(const ShaderInfoBundle& info)
{
    std::vector<PSOManagerShaderBuild::Slot> slots;
    const auto addSlot = [&](br::shaderstore::StageKind kind, const std::optional<ShaderInfo>& shader) {
        if (shader) slots.push_back({ kind, *shader, {} });
    };
    addSlot(br::shaderstore::StageKind::Amplification, info.amplificationShader);
    addSlot(br::shaderstore::StageKind::Mesh, info.meshShader);
    addSlot(br::shaderstore::StageKind::Pixel, info.pixelShader);
    addSlot(br::shaderstore::StageKind::Vertex, info.vertexShader);
    addSlot(br::shaderstore::StageKind::Compute, info.computeShader);
    return slots;
}

// A library's defines as its store key holds them. A fixed-slot library's rewrite depends on its slot list and roots: they
// join the key as one more define, BR_LIBRARY_FIXED_SLOTS, whose value is `slotKey`'s text (keep it alive with the defines).
std::vector<DxcDefine> LibraryStoreDefines(const ShaderLibraryInfo& libraryInfo, const std::vector<DxcDefine>& defines, std::wstring& slotKey)
{
    std::vector<DxcDefine> keyedDefines = defines;
    if (libraryInfo.fixedSlots) {
        std::vector<std::string> combined = libraryInfo.fixedSlots->mandatory;
        combined.push_back("|");
        combined.insert(combined.end(), libraryInfo.fixedSlots->optional.begin(), libraryInfo.fixedSlots->optional.end());
        combined.push_back("|");
        combined.insert(combined.end(), libraryInfo.roots.begin(), libraryInfo.roots.end());
        slotKey = std::to_wstring(org::services::slots::HashSlotList(combined));
        keyedDefines.push_back({ L"BR_LIBRARY_FIXED_SLOTS", slotKey.c_str() });
    }
    return keyedDefines;
}

struct StoredShaders {
    std::vector<std::byte> binary;
    // Set when the bytecode came from the store rather than this compile: the artifact a rejecting device should drop.
    org::services::ShaderStoreHash storedKey;
};

StoredShaders ResolveThroughShaderStore(const ShaderStoreKeys& keys, PSOManagerShaderBuild& build, uint8_t format)
{
    br::shaderstore::NoteRequest();
    if (g_shaderReload && ShaderDumpDirectory()) {
        DirectIncludes includes;
        auto preprocessed = build.Preprocess(nullptr, includes);
        if (!preprocessed.succeeded) throw std::runtime_error(preprocessed.diagnostics);
        auto compiled = build.Compile(nullptr, preprocessed, includes);
        if (!compiled.succeeded) throw std::runtime_error(compiled.diagnostics);
        return { std::move(compiled.binary), {} };
    }

    while (!GetShaderCompileFlightRegistry().TryBecomeOwnerOrWait(keys.variant)) {
    }
    ShaderCompileFlightScope flight(keys.variant);

    org::services::ShaderVariantRequest request;
    request.variantKey = keys.variant;
    request.compileConfigKey = keys.config;
    // RelWithDebInfo embeds debug info, but its source is the preprocessed text, which holds no comments. Sharing
    // across texts that differ only in line markers lets a comment edit reuse an artifact whose line table is off by
    // the lines it added, until that shader next compiles. Recompiling every shader that includes an edited header
    // was the problem this cache exists to fix.
    request.debug = false;
    request.format = format;
    request.rootBytes = std::as_bytes(std::span(keys.recipe));
    request.hasRootBytes = true;
    request.build = &build;
    request.fact = [prefixes = org::services::ShaderIncludePrefixes()](std::string_view name) {
        return org::services::ShaderIncludePrefixFact(name, prefixes, br::shaderstore::SourceRoot());
    };
    build.SetLabel(keys.label);
    const auto resolveStart = std::chrono::steady_clock::now();
    auto result = br::shaderstore::Store().Resolve(request);
    if (br::shaderstore::DiagnosticsEnabled() && result.outcome != org::services::ShaderStoreOutcome::Hit) {
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - resolveStart).count();
        spdlog::info("Shader store {}: {} in {:.0f} ms (miss: {}{}{}) artifact={}", keys.label, br::shaderstore::OutcomeName(result.outcome), ms,
            br::shaderstore::MissName(result.miss), result.changedFile.empty() ? "" : ", changed ", result.changedFile, result.compileKey.ToHex());
    }
    if (result.outcome == org::services::ShaderStoreOutcome::Failed) {
        if (result.failureFromCache) {
            spdlog::error("Shader build of {} failed before with these same sources and is not retried until one changes:\n{}", keys.label, result.diagnostics);
        }
        throw std::runtime_error(result.diagnostics.empty() ? "Shader build of " + keys.label + " failed" : result.diagnostics);
    }
    StoredShaders stored{ std::move(result.binary), {} };
    if (result.outcome != org::services::ShaderStoreOutcome::Compiled) stored.storedKey = result.compileKey;
    return stored;
}

br::shaderstore::BundleArtifact DecodeStoredShaders(const StoredShaders& stored, const std::string& label)
{
    br::shaderstore::BundleArtifact artifact;
    if (!br::shaderstore::DecodeBundle(stored.binary, artifact)) {
        if (stored.storedKey) br::shaderstore::Store().RemoveArtifact(stored.storedKey);
        throw std::runtime_error("Shader store: the artifact for " + label + " is not a valid bundle");
    }
    return artifact;
}

} // namespace

// One table for the renderer's shaders and ORGModuleServices programs, so a module registers its folder once.
void br::RegisterShaderIncludePrefix(std::string_view prefix, const std::filesystem::path& directory)
{
    org::services::RegisterShaderIncludePrefix(std::string(prefix), directory);
}

void br::UnregisterShaderIncludePrefix(std::string_view prefix)
{
    org::services::UnregisterShaderIncludePrefix(prefix);
}

namespace {

// Checks of the generated files under an include prefix, by prefix.
struct GeneratedSourceChecks {
    std::mutex mutex;
    std::vector<std::pair<std::string, std::function<bool(const std::filesystem::path&)>>> checks;

    void Set(std::string_view prefix, std::function<bool(const std::filesystem::path&)> replacement)
    {
        std::scoped_lock lock(mutex);
        for (auto& [existing, check] : checks) {
            if (existing != prefix) continue;
            check = std::move(replacement);
            return;
        }
        checks.emplace_back(std::string(prefix), std::move(replacement));
    }
};

GeneratedSourceChecks& GetRetiredSourceChecks()
{
    static GeneratedSourceChecks checks;
    return checks;
}

GeneratedSourceChecks& GetUnwantedSourceChecks()
{
    static GeneratedSourceChecks checks;
    return checks;
}

} // namespace

void br::RegisterRetiredSourceCheck(std::string_view prefix, std::function<bool(const std::filesystem::path&)> retired)
{
    GetRetiredSourceChecks().Set(prefix, std::move(retired));
}

void br::RegisterUnwantedSourceCheck(std::string_view prefix, std::function<bool(const std::filesystem::path&)> unwanted)
{
    GetUnwantedSourceChecks().Set(prefix, std::move(unwanted));
}

// A device rejected bytecode the store returned: drop that artifact, so the next request builds it from source.
bool PSOManager::DiscardStoredShaders(uint64_t storeKeyHigh, uint64_t storeKeyLow)
{
    const org::services::ShaderStoreHash key{ storeKeyHigh, storeKeyLow };
    if (!key) return false;
    spdlog::warn("Shader store: a device rejected stored artifact {}; it is deleted and builds again", key.ToHex());
    br::shaderstore::Store().RemoveArtifact(key);
    return true;
}

Microsoft::WRL::ComPtr<ID3DBlob> PSOManager::PreprocessShaderSource(
    const std::wstring& filename,
    const std::wstring& entryPoint,
    const std::wstring& target,
    const std::vector<DxcDefine>& defines,
    bool emitSpirv,
    org::services::ShaderIncludeTracker& includes)
{
    const std::filesystem::path& root = br::shaderstore::SourceRoot();
    // A shader named under a virtual prefix (br::RegisterShaderIncludePrefix, e.g. "Hair/...") lives in that prefix's folder.
    const auto prefixes = org::services::ShaderIncludePrefixes();
    const auto prefixed = org::services::ResolveShaderIncludePrefix(std::filesystem::path(filename), prefixes);
    const std::filesystem::path fullPath = prefixed ? *prefixed : root / filename;
    if (!prefixes.empty()) NoteIncludePrefixes(root / filename, std::span(&root, 1), prefixes, includes);
    // Read through the store, so the root file is a dependency like any include. Copied into a blob, not
    // IDxcUtils::LoadFile: for a file that starts with a UTF-8 byte order mark (an editor's or PowerShell's), releasing
    // the blob LoadFile returned corrupted the heap. The mark is dropped.
    const std::string* bytes = includes.Open(fullPath);
    if (!bytes) {
        throw std::runtime_error("Shader source file not found: " + org::PathText(fullPath));
    }
    std::string_view text(*bytes);
    if (text.size() >= 3 && std::memcmp(text.data(), "\xEF\xBB\xBF", 3) == 0) text.remove_prefix(3);
    org::services::slots::ValidateUtf8OrThrow(text, "Shader source file");
    ComPtr<IDxcBlobEncoding> sourceBlob;
    ThrowIfFailed(pUtils->CreateBlob(text.data(), static_cast<UINT32>(text.size()), CP_UTF8, &sourceBlob));
    const DxcBuffer source{ sourceBlob->GetBufferPointer(), sourceBlob->GetBufferSize(), 0 };

    ShaderCompileOptions opts;
    opts.entryPoint = entryPoint;
    opts.target = target;
    opts.defines = defines;
    opts.emitSpirv = emitSpirv;
#if WRITE_DEBUG_FILES
    opts.enableDebugInfo = !OmitsDebugInfo(opts.defines);
#endif
    opts.warningsAsErrors = true;

    std::vector<std::wstring> ownedArgs;
    const auto shaderDir = root / L"shaders";
    auto args = BuildArguments(opts, shaderDir, ownedArgs);
    args.push_back(L"-P"); // Preprocess only

    StoreIncludeHandler includeHandler(*pUtils.Get(), includes);
    auto result = InvokeCompile(source, args, &includeHandler, filename, entryPoint, target);
    Microsoft::WRL::ComPtr<ID3DBlob> preprocessed;
    result->GetOutput(DXC_OUT_HLSL, IID_PPV_ARGS(&preprocessed), nullptr);
    if (!preprocessed) {
        throw std::runtime_error("DXC produced no preprocessed text for " + ws2s(filename));
    }
    return preprocessed;
}

void PSOManager::initialize() {
    createRootSignature();

    initializeShaderCompiler();
}

void PSOManager::initializeShaderCompiler() {
    if (pUtils && pCompiler) {
        return;
    }
    br::RegisterRendererShaderIncludePrefixes();

    HMODULE dxcompiler = LoadLibrary(L"dxcompiler.dll");
    if (!dxcompiler)
    {

        throw std::runtime_error("Failed to load dxcompiler.dll");
    }

    // Get DxcCreateInstance function
    auto DxcCreateInstance = reinterpret_cast<DxcCreateInstanceProc>(
        GetProcAddress(dxcompiler, "DxcCreateInstance"));
    if (!DxcCreateInstance)
    {
        throw std::runtime_error("Failed to get DxcCreateInstance function");
    }
    // Create compiler and library instances, on the scalable allocator (DxcScalableMalloc) when it and DxcCreateInstance2 exist.
    auto DxcCreateInstance2 = reinterpret_cast<DxcCreateInstance2Proc>(GetProcAddress(dxcompiler, "DxcCreateInstance2"));
    if (IMalloc* malloc = br::DxcScalableMalloc::Instance(); malloc && DxcCreateInstance2) {
        DxcCreateInstance2(malloc, CLSID_DxcUtils, IID_PPV_ARGS(pUtils.GetAddressOf()));
        DxcCreateInstance2(malloc, CLSID_DxcCompiler, IID_PPV_ARGS(pCompiler.GetAddressOf()));
    }
    if (!pUtils || !pCompiler) {
        // Each compile then allocates on the process heap, whose lock serializes concurrent compiles (DxcScalableMalloc).
        spdlog::warn("Shader compiler: {}; DXC uses the process heap, and concurrent shader compiles run about 2-3x slower",
            !br::DxcScalableMalloc::Instance() ? "tbbmalloc.dll was not found beside the executable"
            : !DxcCreateInstance2 ? "dxcompiler.dll has no DxcCreateInstance2" : "DxcCreateInstance2 failed on the scalable allocator");
        pUtils.Reset();
        pCompiler.Reset();
        DxcCreateInstance(CLSID_DxcUtils, IID_PPV_ARGS(pUtils.GetAddressOf()));
        DxcCreateInstance(CLSID_DxcCompiler, IID_PPV_ARGS(pCompiler.GetAddressOf()));
    }
}

void PSOManager::Cleanup() {
    // Joins its builds; the pipelines go with it.
    m_pipelineLibrary.reset();
    std::scoped_lock lock(m_cacheMutex, m_livePipelineMutex);
    m_asyncPSOGeneration.fetch_add(1, std::memory_order_acq_rel);
    m_rayTracingPSOCache.clear();
    m_pendingRayTracingPSOs.clear();
    m_onDemandComputePSOCache.clear();
    m_pendingOnDemandComputePSOs.clear();
    m_livePipelines.clear();
    m_liveJobs.clear();
    m_pendingLivePublications.clear();
    m_pendingLiveActivations.clear();
    m_libraryJobs = {};
    {
        // They belong to the device, which this may outlive.
        std::scoped_lock collectionLock(m_rayTracingCollectionMutex);
        m_rayTracingCollections.clear();
    }

    debugPSO.Reset();
    environmentConversionPSO.Reset();
    m_layoutGeneration = std::make_shared<LayoutGeneration>();
    pUtils.Reset();
    pCompiler.Reset();
}

bool PSOManager::HasDeferredVariant(uint32_t shadowingMode, uint32_t variant)
{
    return variant != kDeferredSunShadowVariant || shadowingMode == static_cast<uint32_t>(ShadowingMode::VirtualShadowMaps);
}

br::ComputePipelineDesc PSOManager::DeferredPipelineDesc(UINT psoFlags, uint32_t shadowingMode, uint32_t variant)
{
    auto defines = GetShaderDefines(psoFlags);
    // Each variant is compiled for one shadowing mode, which folds the others out. A shader with every mode compiled in
    // ran at 255 registers in stochastic mode, where the light loop and shadow map lookups are dead code; the stochastic
    // variant is at ~73 (docs/deferred-shading-optimization-experiments.md).
    static constexpr const wchar_t* shadowingModeValues[] = { L"0", L"1", L"2" };
    defines.push_back({ L"DEFERRED_SHADOWING_MODE", shadowingModeValues[std::min<uint32_t>(shadowingMode, 2u)] });
    const bool virtualShadowMaps = shadowingMode == static_cast<uint32_t>(ShadowingMode::VirtualShadowMaps);
    if (!virtualShadowMaps) {
        defines.push_back({ L"LIGHTING_NO_VIRTUAL_SHADOW_MAPS", L"1" });
    } else {
        defines.push_back({ L"VSM_RECEIVER_SCREEN_TRACE", L"1" });
        // The receiver telemetry reads a history texture the graph only has with frame telemetry on.
        if (!br::runtime::renderer_settings::CLodVirtualShadowFrameTelemetryPath().empty()) {
            defines.push_back({ L"VSM_RECEIVER_TELEMETRY", L"1" });
        }
    }
    // Dispatch classification (P4.2): where the pixel comes from, and the lighting class compiled (storage layout 7, plan
    // §6.3: 2 simple, 3 small, 4 general; none: any pixel). Variants: 0 grid, 1 tile list, 2 tile list simple, 3 pixel list
    // small, 4 grid simple, 5 pixel list general, 6 pixel list general4 (deferred.hlsl's class 5: the general class with 4
    // closures, for compiled programs; docs/material/Materials_Program_Bins.md), 7 pixel list single (class 6: the general
    // class sized for one closure, for the complex pixels of one closure with extensions; D133), 8 pixel list small extended (class
    // 7: the small class with the extension code, which variant 3 leaves out; D176), 9 and 10 pixel list general and general4
    // extended (classes 8 and 9: 3 and 4 closures with the extension code, which variants 5 and 6 leave out), 11 pixel
    // list plain single (class 10: one closure without extensions, whose F90 is its own, so the guide targets do not hold it),
    // 12 the sun's shadow of variant 4's pixels, in a dispatch of its own before it (DEFERRED_SUN_SHADOW).
    static constexpr const wchar_t* dispatchValues[] = { L"0", L"1", L"1", L"2", L"0", L"2", L"2", L"2", L"2", L"2", L"2", L"2", L"0" };
    static constexpr const wchar_t* classValues[] = { nullptr, nullptr, L"2", L"3", L"2", L"4", L"5", L"6", L"7", L"8", L"9", L"10", L"2" };
    static_assert(std::size(dispatchValues) == kDeferredVariantCount && std::size(classValues) == kDeferredVariantCount);
    const uint32_t clamped = std::min<uint32_t>(variant, kDeferredVariantCount - 1u);
    defines.push_back({ L"DEFERRED_DISPATCH", dispatchValues[clamped] });
    if (classValues[clamped]) {
        defines.push_back({ L"DEFERRED_FORM_CLASS", classValues[clamped] });
    }
    if (virtualShadowMaps && (clamped == 4u || clamped == kDeferredSunShadowVariant)) {
        defines.push_back({ L"DEFERRED_SUN_SHADOW", clamped == 4u ? L"2" : L"1" });
    }
    br::ComputePipelineDesc desc;
    desc.shader = { L"shaders/deferred.hlsl", L"DeferredCSMain", L"cs_6_6" }; // explicit, so the preprocess's compile matches
    desc.name = "DeferredComputePSO.shadowing=" + std::to_string(shadowingMode) + ".variant=" + std::to_string(variant);
    desc.defines.reserve(defines.size());
    for (const DxcDefine& define : defines) desc.defines.push_back({ define.Name ? define.Name : L"", define.Value ? define.Value : L"" });
    return desc;
}

void PSOManager::PrecompileShaderBundleArtifact(const ShaderInfoBundle& shaderInfoBundle)
{
    // Offline tools do not create a DeviceManager, so compile explicitly for
    // the renderer-host backend and populate the same artifact cache it reads.
    CompileShadersForBackend(shaderInfoBundle, rhi::Backend::D3D12);
}

br::PipelineState PSOManager::MakeComputePipeline(rhi::PipelineLayoutHandle layout,
    const wchar_t* shaderPath,
    const wchar_t* entryPoint,
    std::vector<DxcDefine> defines,
    const char* debugName, std::shared_ptr<const void> layoutOwner, const wchar_t* target)
{
    ComputeRecipe recipe;
    recipe.layout = layout;
    recipe.target = target;
    recipe.layoutOwner = layoutOwner ? std::move(layoutOwner) : CaptureLayoutOwner(layout);
    recipe.shaderPath = shaderPath;
    recipe.entryPoint = entryPoint;
    recipe.debugName = debugName ? debugName : ws2s(entryPoint);
    recipe.defines.reserve(defines.size());
    for (const DxcDefine& define : defines) {
        recipe.defines.push_back({
            define.Name ? define.Name : L"",
            define.Value ? define.Value : L""
        });
    }
    br::PipelineState pipeline = BuildComputePipeline(recipe);
    return RegisterComputePipeline(std::move(pipeline), std::move(recipe));
}

br::PipelineState PSOManager::BuildComputePipeline(const ComputeRecipe& recipe, const br::diagnostics::RecompileOptions* options)
{
    std::vector<OwnedDefine> ownedDefines = recipe.defines;
    if (options) {
        for (const auto& [name, value] : options->defineOverrides) {
            auto existing = std::ranges::find_if(ownedDefines, [&](const OwnedDefine& define) {
                return define.name == name;
            });
            if (existing == ownedDefines.end()) {
                ownedDefines.push_back({ name, value });
            } else {
                existing->value = value;
            }
        }
    }

    std::vector<DxcDefine> defines;
    defines.reserve(ownedDefines.size());
    for (const OwnedDefine& define : ownedDefines) {
        defines.push_back({ define.name.c_str(), define.value.c_str() });
    }

    ShaderInfoBundle sib;
    sib.computeShader = { recipe.shaderPath, recipe.entryPoint, recipe.target };
    sib.defines = defines;
    auto compiled = CompileShaders(sib);

    rhi::SubobjLayout soLayout{ recipe.layout };
    rhi::SubobjShader soCS{ rhi::ShaderStage::Compute, rhi::DXIL(compiled.computeShader.Get()), ws2s(recipe.entryPoint) };

    const rhi::PipelineStreamItem items[] = {
        rhi::Make(soLayout),
        rhi::Make(soCS),
    };

    auto dev = DeviceManager::GetInstance().GetDevice();
    rhi::PipelinePtr pso;
    const auto start = std::chrono::steady_clock::now();
    auto result = dev.CreatePipeline(items, (uint32_t)std::size(items), pso);
    if (br::MayRefuseBytecode(result) && DiscardStoredShaders(compiled.storeKeyHigh, compiled.storeKeyLow)) {
        // Built from source once more: a stored artifact the device rejects must not fail the pipeline.
        compiled = CompileShaders(sib);
        soCS.bytecode = rhi::DXIL(compiled.computeShader.Get());
        const rhi::PipelineStreamItem retryItems[] = { rhi::Make(soLayout), rhi::Make(soCS) };
        result = dev.CreatePipeline(retryItems, (uint32_t)std::size(retryItems), pso);
    }
    if (Failed(result)) {
        throw std::runtime_error("Failed to create compute PSO (RHI)");
    }
    br::LogSlowPipeline(recipe.debugName.empty() ? ws2s(recipe.shaderPath) : recipe.debugName, start, compiled.computeShader->GetBufferSize());
    if (!recipe.debugName.empty()) {
        pso->SetName(recipe.debugName.c_str());
    }

    br::PipelineState out{
        std::move(pso),
        compiled.resourceIDsHash,
        compiled.resourceDescriptorSlots, recipe.layoutOwner, recipe.layout
    };
    auto payload = out.GetPayload();
    payload->bytecodeHash = HashBytesStable(
        compiled.computeShader->GetBufferPointer(),
        compiled.computeShader->GetBufferSize());
    uint64_t sourceHash = HashStringStable(ws2s(recipe.shaderPath));
    util::hash_combine_u64(sourceHash, HashStringStable(ws2s(recipe.entryPoint)));
    for (const OwnedDefine& define : ownedDefines) {
        util::hash_combine_u64(sourceHash, HashStringStable(ws2s(define.name)));
        util::hash_combine_u64(sourceHash, HashStringStable(ws2s(define.value)));
    }
    payload->sourceHash = sourceHash;
    payload->label = options && !options->label.empty() ? options->label : "initial";

    return out;
}

namespace {
bool IsRayTracingGeneralStage(rhi::ShaderStage stage) {
    return stage == rhi::ShaderStage::RayGen || stage == rhi::ShaderStage::Miss || stage == rhi::ShaderStage::Callable;
}

uint64_t HashRayTracingRecipe(const RayTracingPipelineRecipe& recipe) {
    uint64_t hash = HashStringStable(ws2s(recipe.libraryPath));
    const auto mixString = [&hash](const std::string& value) { util::hash_combine_u64(hash, HashStringStable(value)); };
    mixString(ws2s(recipe.target));
    mixString(recipe.debugName);
    for (const auto& [name, value] : recipe.defines) {
        mixString(ws2s(name));
        mixString(ws2s(value));
    }
    for (const auto& shader : recipe.shaders) {
        util::hash_combine_u64(hash, static_cast<uint64_t>(shader.stage));
        mixString(shader.exportName);
    }
    for (const auto& group : recipe.hitGroups) {
        mixString(group.name);
        mixString(group.closestHit);
        mixString(group.anyHit);
    }
    for (const auto& library : recipe.libraries) {
        mixString(ws2s(library.path));
        for (const auto& [name, value] : library.defines) {
            mixString(ws2s(name));
            mixString(ws2s(value));
        }
        for (const auto& shader : library.shaders) {
            util::hash_combine_u64(hash, static_cast<uint64_t>(shader.stage));
            mixString(shader.exportName);
        }
    }
    util::hash_combine_u64(hash, recipe.maxPayloadBytes);
    util::hash_combine_u64(hash, recipe.maxAttributeBytes);
    util::hash_combine_u64(hash, recipe.maxRecursionDepth);
    util::hash_combine_u64(hash, static_cast<uint64_t>(recipe.flags));
    return hash;
}
}

std::vector<std::string> RayTracingPipelineRecipe::GroupNames() const {
    std::vector<std::string> names;
    names.reserve(shaders.size() + hitGroups.size());
    for (const Shader& shader : shaders) {
        if (IsRayTracingGeneralStage(shader.stage)) names.push_back(shader.exportName);
    }
    for (const Library& library : libraries) {
        for (const Shader& shader : library.shaders) {
            if (IsRayTracingGeneralStage(shader.stage)) names.push_back(shader.exportName);
        }
    }
    for (const HitGroup& group : hitGroups) names.push_back(group.name);
    return names;
}

br::PipelineState PSOManager::BuildRayTracingPipeline(const RayTracingPipelineRecipe& recipe, bool discardRefused)
{
    if (DeviceManager::GetInstance().GetBackend() != rhi::Backend::D3D12) {
        throw std::runtime_error("Ray tracing pipeline '" + recipe.debugName + "' needs the D3D12 backend");
    }
    std::vector<DxcDefine> defines;
    defines.reserve(recipe.defines.size());
    for (const auto& [name, value] : recipe.defines) defines.push_back({ name.c_str(), value.c_str() });
    ShaderLibraryBundle library = CompileShaderLibrary(ShaderLibraryInfo(recipe.libraryPath, recipe.target), defines);
    rhi::ShaderBinary bytecode = rhi::DXIL(library.libraryBlob.Get());

    // Further libraries, on the main library's descriptor slots (a material program's closest hit).
    std::vector<ShaderLibraryBundle> extraLibraries;
    extraLibraries.reserve(recipe.libraries.size());
    for (size_t index = 0; index < recipe.libraries.size(); ++index) {
        const auto& extra = recipe.libraries[index];
        ShaderLibraryInfo info(extra.path, recipe.target);
        info.fixedSlots = library.slotNames;
        for (const auto& shader : extra.shaders) info.roots.push_back(shader.exportName);
        std::vector<DxcDefine> extraDefines;
        extraDefines.reserve(extra.defines.size());
        for (const auto& [name, value] : extra.defines) extraDefines.push_back({ name.c_str(), value.c_str() });
        extraLibraries.push_back(CompileShaderLibrary(info, extraDefines));
    }

    std::vector<rhi::SubobjShader> shaders;
    shaders.reserve(recipe.shaders.size() + recipe.libraries.size());
    std::vector<rhi::RayTracingShaderGroupDesc> groups;
    groups.reserve(recipe.shaders.size() + recipe.hitGroups.size());
    const auto addGeneralGroup = [&groups](const RayTracingPipelineRecipe::Shader& shader) {
        if (IsRayTracingGeneralStage(shader.stage)) {
            groups.push_back({
                .type = rhi::RayTracingShaderGroupType::General,
                .name = shader.exportName.c_str(),
                .generalShader = shader.exportName.c_str(),
            });
        }
    };
    for (const auto& shader : recipe.shaders) {
        shaders.push_back({ shader.stage, bytecode, shader.exportName });
        addGeneralGroup(shader);
    }
    for (size_t index = 0; index < recipe.libraries.size(); ++index) {
        const rhi::ShaderBinary extraBytecode = rhi::DXIL(extraLibraries[index].libraryBlob.Get());
        for (const auto& shader : recipe.libraries[index].shaders) {
            shaders.push_back({ shader.stage, extraBytecode, shader.exportName });
            addGeneralGroup(shader);
        }
    }
    for (const auto& group : recipe.hitGroups) {
        groups.push_back({
            .type = rhi::RayTracingShaderGroupType::TrianglesHitGroup,
            .name = group.name.c_str(),
            .closestHitShader = group.closestHit.empty() ? nullptr : group.closestHit.c_str(),
            .anyHitShader = group.anyHit.empty() ? nullptr : group.anyHit.c_str(),
        });
    }

    const rhi::PipelineLayoutHandle layout = GetComputeRootSignature().GetHandle();

    // Each further library's closest hits and hit groups as a collection, compiled once and in parallel: the driver compiles a
    // collection's shaders when it is created, so a state object that adds a program links the others. Any collection the
    // device refuses leaves every library in the state object, as before.
    std::vector<std::shared_ptr<rhi::PipelinePtr>> collections;
    std::vector<rhi::PipelineHandle> collectionHandles;
    if (!recipe.libraries.empty()) {
        collections.resize(recipe.libraries.size());
        std::vector<uint64_t> keys(recipe.libraries.size());
        std::vector<size_t> missing;
        {
            std::scoped_lock lock(m_rayTracingCollectionMutex);
            for (size_t index = 0; index < recipe.libraries.size(); ++index) {
                uint64_t key = HashBytesStable(extraLibraries[index].libraryBlob->GetBufferPointer(), extraLibraries[index].libraryBlob->GetBufferSize());
                util::hash_combine_u64(key, recipe.maxPayloadBytes);
                util::hash_combine_u64(key, recipe.maxAttributeBytes);
                util::hash_combine_u64(key, recipe.maxRecursionDepth);
                util::hash_combine_u64(key, static_cast<uint64_t>(recipe.flags));
                util::hash_combine_u64(key, layout.index);
                util::hash_combine_u64(key, layout.generation);
                keys[index] = key;
                if (const auto found = m_rayTracingCollections.find(key); found != m_rayTracingCollections.end()) {
                    collections[index] = found->second.pipeline;
                    found->second.lastUsedReload = m_rayTracingCollectionReload;
                }
                else missing.push_back(index);
            }
        }
        std::atomic<bool> refused{ false };
        std::atomic<int> refusedCode{ 0 };
        TaskSchedulerManager::GetInstance().ParallelFor("PSOManager::RayTracingCollections", missing.size(), [&](std::size_t work) {
            const size_t index = missing[work];
            const auto& extra = recipe.libraries[index];
            const rhi::ShaderBinary extraBytecode = rhi::DXIL(extraLibraries[index].libraryBlob.Get());
            std::vector<rhi::SubobjShader> collectionShaders;
            std::vector<rhi::RayTracingShaderGroupDesc> collectionGroups;
            for (const auto& shader : extra.shaders) {
                collectionShaders.push_back({ shader.stage, extraBytecode, shader.exportName });
                if (IsRayTracingGeneralStage(shader.stage)) {
                    collectionGroups.push_back({ .type = rhi::RayTracingShaderGroupType::General, .name = shader.exportName.c_str(),
                        .generalShader = shader.exportName.c_str() });
                }
                for (const auto& group : recipe.hitGroups) {
                    if (group.closestHit != shader.exportName) continue;
                    collectionGroups.push_back({ .type = rhi::RayTracingShaderGroupType::TrianglesHitGroup, .name = group.name.c_str(),
                        .closestHitShader = group.closestHit.c_str(), .anyHitShader = group.anyHit.empty() ? nullptr : group.anyHit.c_str() });
                }
            }
            rhi::SubobjRayTracingPipeline collection{};
            collection.globalLayout = layout;
            collection.shaders = { collectionShaders.data(), static_cast<uint32_t>(collectionShaders.size()) };
            collection.shaderGroups = { collectionGroups.data(), static_cast<uint32_t>(collectionGroups.size()) };
            collection.shaderConfig.maxPayloadSizeInBytes = recipe.maxPayloadBytes;
            collection.shaderConfig.maxAttributeSizeInBytes = recipe.maxAttributeBytes;
            collection.pipelineConfig.maxTraceRecursionDepth = recipe.maxRecursionDepth;
            collection.flags = recipe.flags;
            collection.library = true;
            const rhi::PipelineStreamItem collectionItems[] = { rhi::Make(collection) };
            rhi::PipelinePtr made;
            const auto start = std::chrono::steady_clock::now();
            const auto result = collectionGroups.empty() ? rhi::Result::InvalidArgument : DeviceManager::GetInstance().GetDevice().CreatePipeline(collectionItems, 1u, made);
            if (Failed(result)) {
                refusedCode.store(static_cast<int>(result), std::memory_order_relaxed);
                refused.store(true, std::memory_order_relaxed);
                return;
            }
            br::LogSlowPipeline(recipe.debugName + " collection " + collectionGroups.front().name, start, extraLibraries[index].libraryBlob->GetBufferSize());
            collections[index] = std::make_shared<rhi::PipelinePtr>(std::move(made));
        });
        if (refused.load()) {
            static std::atomic<bool> warned{ false };
            if (!warned.exchange(true)) spdlog::warn("Ray tracing pipeline '{}': the device refused a closest hit collection (result {}); building without collections", recipe.debugName, refusedCode.load());
            collections.clear();
        } else {
            std::scoped_lock lock(m_rayTracingCollectionMutex);
            for (const size_t index : missing)
                m_rayTracingCollections.insert_or_assign(keys[index], RayTracingCollection{ collections[index], m_rayTracingCollectionReload });
            for (const auto& collection : collections) collectionHandles.push_back((*collection)->GetHandle());
        }
    }
    if (!collectionHandles.empty()) {
        // The collections define the further libraries' shaders and the hit groups of their closest hits.
        std::unordered_set<std::string> inCollections;
        for (const auto& extra : recipe.libraries) {
            for (const auto& shader : extra.shaders) inCollections.insert(shader.exportName);
        }
        std::vector<std::string> order;
        std::vector<std::string> collectionOrder;
        for (const auto& group : groups) {
            const bool collected = inCollections.contains(group.generalShader ? group.generalShader : "")
                || inCollections.contains(group.closestHitShader ? group.closestHitShader : "");
            (collected ? collectionOrder : order).push_back(group.name);
        }
        // The handles are read in the recipe's group order (GroupNames): the state object's own groups, then the collections'.
        // Collections' groups are ordered by library, so they must also come last in the recipe.
        order.insert(order.end(), collectionOrder.begin(), collectionOrder.end());
        std::vector<std::string> byLibrary;
        for (const auto& extra : recipe.libraries) {
            for (const auto& shader : extra.shaders) {
                if (IsRayTracingGeneralStage(shader.stage)) byLibrary.push_back(shader.exportName);
                for (const auto& group : recipe.hitGroups) {
                    if (group.closestHit == shader.exportName) byLibrary.push_back(group.name);
                }
            }
        }
        if (order == recipe.GroupNames() && std::ranges::equal(collectionOrder, byLibrary)) {
            std::erase_if(shaders, [&](const rhi::SubobjShader& shader) { return inCollections.contains(shader.entryPoint); });
            std::erase_if(groups, [&](const rhi::RayTracingShaderGroupDesc& group) {
                return inCollections.contains(group.generalShader ? group.generalShader : "") || inCollections.contains(group.closestHitShader ? group.closestHitShader : "");
            });
        } else {
            collectionHandles.clear();
        }
    }

    rhi::SubobjRayTracingPipeline description{};
    description.globalLayout = layout;
    description.shaders = { shaders.data(), static_cast<uint32_t>(shaders.size()) };
    description.shaderGroups = { groups.data(), static_cast<uint32_t>(groups.size()) };
    description.shaderConfig.maxPayloadSizeInBytes = recipe.maxPayloadBytes;
    description.shaderConfig.maxAttributeSizeInBytes = recipe.maxAttributeBytes;
    description.pipelineConfig.maxTraceRecursionDepth = recipe.maxRecursionDepth;
    description.flags = recipe.flags;
    description.libraries = { collectionHandles.data(), static_cast<uint32_t>(collectionHandles.size()) };
    const rhi::PipelineStreamItem items[] = { rhi::Make(description) };

    rhi::PipelinePtr pso;
    const auto start = std::chrono::steady_clock::now();
    const auto created = DeviceManager::GetInstance().GetDevice().CreatePipeline(items, static_cast<uint32_t>(std::size(items)), pso);
    if (discardRefused && br::MayRefuseBytecode(created)) {
        // Built from source once more: a stored artifact the device rejects must not fail the pipeline. The device does not say
        // which library it refused, so every stored one goes.
        bool discarded = DiscardStoredShaders(library.storeKeyHigh, library.storeKeyLow);
        for (const ShaderLibraryBundle& extra : extraLibraries) discarded |= DiscardStoredShaders(extra.storeKeyHigh, extra.storeKeyLow);
        if (discarded) return BuildRayTracingPipeline(recipe, false);
    }
    if (Failed(created)) {
        throw std::runtime_error("Failed to create ray tracing pipeline '" + recipe.debugName + "'");
    }
    if (!recipe.debugName.empty()) pso->SetName(recipe.debugName.c_str());
    br::LogSlowPipeline(recipe.debugName, start, library.libraryBlob->GetBufferSize());

    br::PipelineState out{ std::move(pso), library.resourceIDsHash, library.resourceDescriptorSlots, CaptureLayoutOwner(layout), layout };
    const auto payload = out.GetPayload();
    payload->bytecodeHash = HashBytesStable(library.libraryBlob->GetBufferPointer(), library.libraryBlob->GetBufferSize());
    payload->sourceHash = HashRayTracingRecipe(recipe);
    payload->label = "initial";
    return out;
}

br::PipelineState PSOManager::MakeRayTracingPipeline(RayTracingPipelineRecipe recipe)
{
    const uint64_t recipeHash = HashRayTracingRecipe(recipe);
    const auto findExisting = [&]() -> const LivePipelineEntry* {
        const auto existing = std::ranges::find_if(m_livePipelines, [recipeHash](const auto& item) {
            return item.second.rayTracingRecipeHash == recipeHash;
        });
        return existing == m_livePipelines.end() ? nullptr : &existing->second;
    };
    {
        std::scoped_lock lock(m_livePipelineMutex);
        if (const LivePipelineEntry* existing = findExisting()) return existing->state;
    }

    br::PipelineState pipeline = BuildRayTracingPipeline(recipe);

    std::scoped_lock lock(m_livePipelineMutex);
    if (const LivePipelineEntry* existing = findExisting()) return existing->state;
    const std::string baseId = recipe.debugName.empty() ? ws2s(recipe.libraryPath) : recipe.debugName;
    std::string id = baseId;
    for (uint32_t suffix = 2; m_livePipelines.contains(id); ++suffix) id = baseId + "#" + std::to_string(suffix);
    LivePipelineEntry entry;
    entry.id = id;
    entry.displayName = baseId;
    entry.kind = br::extensions::PipelineKind::RayTracing;
    entry.state = pipeline;
    entry.shaderPaths.push_back(ws2s(recipe.libraryPath));
    entry.rayTracingRecipeHash = recipeHash;
    entry.rebuildWithDefines = [this, recipe](const std::map<std::wstring, std::wstring>& overrides) {
        RayTracingPipelineRecipe modified = recipe;
        for (const auto& [name, value] : overrides) {
            auto it = std::find_if(modified.defines.begin(), modified.defines.end(), [&name](const auto& define) { return define.first == name; });
            if (it != modified.defines.end()) it->second = value;
            else modified.defines.emplace_back(name, value);
        }
        return BuildRayTracingPipeline(modified);
    };
    entry.rebuild = [this, recipe = std::move(recipe)]() { return BuildRayTracingPipeline(recipe); };
    entry.generations.push_back(pipeline.GetPayload());
    m_livePipelines.emplace(std::move(id), std::move(entry));
    return pipeline;
}

const br::PipelineState* PSOManager::TryGetComputePipeline(const std::wstring& shaderPath, const std::wstring& entryPoint,
    const std::vector<std::pair<std::wstring, std::wstring>>& defines, const std::string& debugName)
{
    uint64_t key = 14695981039346656037ull;
    const auto mix = [&key](std::wstring_view text) {
        for (const wchar_t c : text) key = (key ^ static_cast<uint64_t>(c)) * 1099511628211ull;
        key = (key ^ 0xFFFFull) * 1099511628211ull;
    };
    mix(shaderPath);
    mix(entryPoint);
    for (const auto& [name, value] : defines) {
        mix(name);
        mix(value);
    }
    return TryGetOrRequestPipelineState(
        &PSOManager::m_onDemandComputePSOCache,
        &PSOManager::m_pendingOnDemandComputePSOs,
        key,
        "PSOManager::CompileOnDemandComputePSO",
        [this, shaderPath, entryPoint, defines, debugName]() {
            std::vector<DxcDefine> dxcDefines;
            for (const auto& [name, value] : defines) dxcDefines.push_back({ name.c_str(), value.c_str() });
            return MakeComputePipeline(GetComputeRootSignature().GetHandle(), shaderPath.c_str(), entryPoint.c_str(), dxcDefines, debugName.c_str());
        });
}

const br::PipelineState* PSOManager::TryGetRayTracingPipeline(const RayTracingPipelineRecipe& recipe)
{
    return TryGetOrRequestPipelineState(
        &PSOManager::m_rayTracingPSOCache,
        &PSOManager::m_pendingRayTracingPSOs,
        HashRayTracingRecipe(recipe),
        "PSOManager::CompileRayTracingPSO",
        [this, recipe]() { return MakeRayTracingPipeline(recipe); });
}

br::PipelineState PSOManager::RegisterComputePipeline(br::PipelineState state, ComputeRecipe recipe)
{
    std::scoped_lock lock(m_livePipelineMutex);
    std::string id = recipe.debugName.empty() ? ws2s(recipe.entryPoint) : recipe.debugName;
    if (const auto existing = m_livePipelines.find(id); existing != m_livePipelines.end()) {
        const ComputeRecipe& registered = existing->second.computeRecipe;
        const bool sameRecipe =
            registered.layout.index == recipe.layout.index &&
            registered.layout.generation == recipe.layout.generation &&
            registered.shaderPath == recipe.shaderPath &&
            registered.entryPoint == recipe.entryPoint &&
            registered.defines.size() == recipe.defines.size() &&
            std::ranges::equal(
                registered.defines,
                recipe.defines,
                {},
                [](const OwnedDefine& define) {
                    return std::pair{ define.name, define.value };
                },
                [](const OwnedDefine& define) {
                    return std::pair{ define.name, define.value };
                });
        if (sameRecipe) {
            return existing->second.state;
        }
        const std::string baseId = id;
        uint32_t suffix = 2;
        while (m_livePipelines.contains(id)) {
            id = baseId + "#" + std::to_string(suffix++);
        }
    }

    auto payload = state.GetPayload();
    LivePipelineEntry entry;
    entry.id = id;
    entry.displayName = recipe.debugName;
    entry.kind = br::extensions::PipelineKind::Compute;
    entry.state = state;
    entry.shaderPaths.push_back(ws2s(recipe.shaderPath));
    entry.supportsDefineOverrides = true;
    entry.computeRecipe = std::move(recipe);
    entry.generations.push_back(std::move(payload));
    m_livePipelines.emplace(id, std::move(entry));
    return state;
}

br::PipelineState PSOManager::RegisterPipeline(
    br::PipelineState state,
    std::string id,
    std::string displayName,
    br::extensions::PipelineKind kind,
    std::function<br::PipelineState()> rebuild)
{
    std::scoped_lock lock(m_livePipelineMutex);
    const auto slot = state.GetSlot();
    for (const auto& [_, existing] : m_livePipelines) {
        if (existing.state.GetSlot() == slot) {
            return state;
        }
    }
    const std::string baseId = id;
    uint32_t suffix = 2;
    while (m_livePipelines.contains(id)) {
        id = baseId + "#" + std::to_string(suffix++);
    }
    LivePipelineEntry entry;
    entry.id = id;
    entry.displayName = std::move(displayName);
    entry.kind = kind;
    entry.state = state;
    entry.rebuild = std::move(rebuild);
    entry.generations.push_back(state.GetPayload());
    m_livePipelines.emplace(id, std::move(entry));
    return state;
}

std::vector<DxcDefine> PSOManager::GetShaderDefines(UINT psoFlags) {
    std::vector<DxcDefine> defines = {};
    if (psoFlags & PSOFlags::PSO_IMAGE_BASED_LIGHTING) {
        DxcDefine macro;
        macro.Value = L"1";
        macro.Name = L"PSO_IMAGE_BASED_LIGHTING";
        defines.insert(defines.begin(), macro);
    }
	if (psoFlags & PSOFlags::PSO_CLUSTERED_LIGHTING) {
		DxcDefine macro;
		macro.Value = L"1";
		macro.Name = L"PSO_CLUSTERED_LIGHTING";
		defines.insert(defines.begin(), macro);
	}
	if (psoFlags & PSOFlags::PSO_PREPASS) {
		DxcDefine macro;
		macro.Value = L"1";
		macro.Name = L"PSO_PREPASS";
		defines.insert(defines.begin(), macro);
	}
    if (psoFlags & PSOFlags::PSO_DEFERRED) {
        DxcDefine macro;
        macro.Value = L"1";
        macro.Name = L"PSO_DEFERRED";
        defines.insert(defines.begin(), macro);
	}
    if (!(psoFlags & PSOFlags::PSO_SCREENSPACE_REFLECTIONS)) {
        DxcDefine macro;
        macro.Value = L"1";
        macro.Name = L"PSO_SPECULAR_IBL";
        defines.insert(defines.begin(), macro);
	}

    return defines;
}

namespace {
void RecordShaderLibrary(const ShaderLibraryInfo& info, const std::vector<DxcDefine>& defines);
std::string SerializeLibrarySource(const ShaderLibraryInfo& info, const std::vector<DxcDefine>& defines);
}

ShaderLibraryBundle PSOManager::CompileShaderLibrary(const ShaderLibraryInfo& libraryInfo, const std::vector<DxcDefine>& defines) {
	const rhi::Backend backend = DeviceManager::GetInstance().GetBackend();
	if (backend == rhi::Backend::D3D12) RecordShaderLibrary(libraryInfo, defines);
	return CompileShaderLibraryForBackend(libraryInfo, defines, backend);
}

ShaderLibraryBundle PSOManager::CompileShaderLibraryForBackend(const ShaderLibraryInfo& libraryInfo, const std::vector<DxcDefine>& defines, rhi::Backend backend) {
	const uint8_t format = GetShaderStoreFormat(backend);
	const bool emitSpirv = format == br::shaderstore::kFormatBundleSpirv;

	std::vector<PSOManagerShaderBuild::Slot> slots;
	slots.push_back({ br::shaderstore::StageKind::Library, ShaderInfo(libraryInfo.filename, L"", libraryInfo.target), {} });
	// A fixed-slot library's rewrite depends on its slot list and roots: they join the key as one more define.
	std::wstring slotKey;
	const std::vector<DxcDefine> keyedDefines = LibraryStoreDefines(libraryInfo, defines, slotKey);
	const ShaderStoreKeys keys = MakeShaderStoreKeys(slots, keyedDefines, format, true, false, true);
	// A miss alone pays preprocessing, the BRSL rewrite and compilation (as a library target, without an entry point).
	PSOManagerShaderBuild build(*this, std::move(slots), keyedDefines, emitSpirv, true, libraryInfo.fixedSlots, libraryInfo.roots);
	const StoredShaders stored = ResolveThroughShaderStore(keys, build, format);
	const br::shaderstore::BundleArtifact artifact = DecodeStoredShaders(stored, keys.label);
	if (artifact.stages.size() != 1 || artifact.stages.front().kind != br::shaderstore::StageKind::Library) {
		if (stored.storedKey) br::shaderstore::Store().RemoveArtifact(stored.storedKey);
		throw std::runtime_error("Shader store: the artifact for library " + keys.label + " holds no library");
	}

	ShaderLibraryBundle bundle;
	if (!CreateBlobFromBytes(pUtils.Get(), artifact.stages.front().bytecode, bundle.libraryBlob)) {
		throw std::runtime_error("Shader store: could not create a blob for library " + keys.label);
	}
	for (const std::string& id : artifact.mandatoryIds) {
		bundle.resourceDescriptorSlots.mandatoryResourceDescriptorSlots.push_back(ResolveRuntimeResourceIdentifier(id));
	}
	for (const std::string& id : artifact.optionalIds) {
		bundle.resourceDescriptorSlots.optionalResourceDescriptorSlots.push_back(ResolveRuntimeResourceIdentifier(id));
	}
	bundle.slotNames = libraryInfo.fixedSlots ? libraryInfo.fixedSlots : std::make_shared<const ShaderLibrarySlots>(
		ShaderLibrarySlots{ artifact.mandatoryIds, artifact.optionalIds, SerializeLibrarySource(libraryInfo, defines) });
	bundle.resourceIDsHash = artifact.resourceIdsHash;
	bundle.storeKeyHigh = stored.storedKey.high;
	bundle.storeKeyLow = stored.storedKey.low;
	return bundle;
}


// ---------------------------------------------------------------------------
// The compile manifest: every shader bundle a run compiles for D3D12, one line each, so an offline tool can compile the
// same bundles again after the sources change (PSOManager::PrecompileRecordedShaderBundles). The variants only the
// runtime requests (terrain material evaluation, the graph's pass pipelines) would otherwise rebuild at runtime after an
// edit to a file they read. A line is the recipe, not the sources: it names files, entries, targets, defines and flags.
namespace {

constexpr char kManifestField = '\t';
constexpr char kManifestPart = '\x1f';
constexpr char kManifestDefine = '\x1e';

std::string SerializeShaderBundle(const ShaderInfoBundle& info)
{
    std::string line;
    const auto slot = [&](const std::optional<ShaderInfo>& shader) {
        if (shader) line += ws2s(shader->filename) + kManifestPart + ws2s(shader->entryPoint) + kManifestPart + ws2s(shader->target);
        line += kManifestField;
    };
    slot(info.vertexShader);
    slot(info.pixelShader);
    slot(info.amplificationShader);
    slot(info.meshShader);
    slot(info.computeShader);
    line += info.enableDebugInfo ? '1' : '0';
    line += kManifestField;
    line += info.warningsAsErrors ? '1' : '0';
    line += kManifestField;
    for (const auto& define : info.defines) {
        line += ws2s(define.Name ? define.Name : L"") + kManifestPart + ws2s(define.Value ? define.Value : L"") + kManifestDefine;
    }
    return line;
}

std::string SerializeDefines(const std::vector<DxcDefine>& defines)
{
    std::string text;
    for (const auto& define : defines) {
        text += ws2s(define.Name ? define.Name : L"") + kManifestPart + ws2s(define.Value ? define.Value : L"") + kManifestDefine;
    }
    return text;
}

// A ray tracing library's line: "lib", its file, its target and its defines. A library on another's slots
// (ShaderLibraryInfo::fixedSlots: a material program's path tracer closest hit) adds that library's file, target and defines
// (ShaderLibrarySlots::source) and its own roots. The slot names and roots are part of its store key (BR_LIBRARY_FIXED_SLOTS):
// a line without them replayed a key no launch asks for, so the launch's own went stale when a file it reads changed.
// The replay takes the slots from the other library compiled again, so they follow an edit to that library too.
constexpr char kManifestLibrary[] = "lib";

// A library's file, target and defines, as its line holds them.
std::string SerializeLibrarySource(const ShaderLibraryInfo& info, const std::vector<DxcDefine>& defines)
{
    return ws2s(info.filename) + kManifestField + ws2s(info.target) + kManifestField + SerializeDefines(defines);
}

std::string SerializeShaderLibrary(const ShaderLibraryInfo& info, const std::vector<DxcDefine>& defines)
{
    std::string line = std::string(kManifestLibrary) + kManifestField + SerializeLibrarySource(info, defines);
    if (info.fixedSlots) {
        line += kManifestField + info.fixedSlots->source + kManifestField;
        for (const auto& root : info.roots) line += root + kManifestPart;
    }
    return line;
}

std::vector<std::string> SplitManifest(const std::string& text, char separator)
{
    std::vector<std::string> parts;
    std::size_t start = 0;
    for (;;) {
        const auto end = text.find(separator, start);
        parts.push_back(text.substr(start, end == std::string::npos ? std::string::npos : end - start));
        if (end == std::string::npos) return parts;
        start = end + 1;
    }
}

// A parsed line. The bundle's define pointers point into `strings`, which never reallocates after parsing.
struct RecordedShaderBundle {
    ShaderInfoBundle bundle;
    std::vector<std::wstring> strings;
    // Set for a library's line: then only bundle.defines is used.
    std::optional<ShaderLibraryInfo> library;
};

// Fills recorded's defines from a manifest field. False if the field is malformed.
bool ParseManifestDefines(const std::string& field, RecordedShaderBundle& recorded)
{
    std::vector<std::pair<std::string, std::string>> defines;
    for (const auto& entry : SplitManifest(field, kManifestDefine)) {
        if (entry.empty()) continue;
        const auto parts = SplitManifest(entry, kManifestPart);
        if (parts.size() != 2) return false;
        defines.emplace_back(parts[0], parts[1]);
    }
    recorded.strings.reserve(defines.size() * 2);
    for (const auto& [name, value] : defines) {
        recorded.strings.push_back(s2ws(name));
        recorded.strings.push_back(s2ws(value));
    }
    for (std::size_t index = 0; index < defines.size(); ++index) {
        recorded.bundle.defines.push_back({ recorded.strings[index * 2].c_str(), recorded.strings[index * 2 + 1].c_str() });
    }
    return true;
}

std::unique_ptr<RecordedShaderBundle> ParseShaderBundle(const std::string& line)
{
    const auto fields = SplitManifest(line, kManifestField);
    if ((fields.size() == 4 || fields.size() == 8) && fields[0] == kManifestLibrary) {
        auto recorded = std::make_unique<RecordedShaderBundle>();
        recorded->library.emplace(s2ws(fields[1]), s2ws(fields[2]));
        if (!ParseManifestDefines(fields[3], *recorded)) return nullptr;
        if (fields.size() == 8) {
            // Its slots by their library only: CompileRecordedLibrary fills in the names.
            ShaderLibrarySlots slots;
            slots.source = fields[4] + kManifestField + fields[5] + kManifestField + fields[6];
            if (!ParseShaderBundle(std::string(kManifestLibrary) + kManifestField + slots.source)) return nullptr;
            recorded->library->fixedSlots = std::make_shared<const ShaderLibrarySlots>(std::move(slots));
            for (auto& root : SplitManifest(fields[7], kManifestPart)) if (!root.empty()) recorded->library->roots.push_back(std::move(root));
        } else if (std::ranges::any_of(recorded->bundle.defines, [](const DxcDefine& define) {
            return define.Name && std::wstring_view(define.Name) == L"PATH_TRACE_PROGRAM"; })) {
            return nullptr; // a closest hit's line from before lines held its slots' library: not a key any launch asks for
        }
        return recorded;
    }
    if (fields.size() != 8) return nullptr;
    auto recorded = std::make_unique<RecordedShaderBundle>();
    auto& bundle = recorded->bundle;
    std::optional<ShaderInfo>* slots[] = {
        &bundle.vertexShader, &bundle.pixelShader, &bundle.amplificationShader, &bundle.meshShader, &bundle.computeShader };
    for (std::size_t index = 0; index < 5; ++index) {
        if (fields[index].empty()) continue;
        const auto parts = SplitManifest(fields[index], kManifestPart);
        if (parts.size() != 3) return nullptr;
        *slots[index] = ShaderInfo(s2ws(parts[0]), s2ws(parts[1]), s2ws(parts[2]));
    }
    bundle.enableDebugInfo = fields[5] == "1";
    bundle.warningsAsErrors = fields[6] == "1";
    if (!ParseManifestDefines(fields[7], *recorded)) return nullptr;
    return recorded;
}

std::filesystem::path ShaderBundleManifestPath()
{
    // <cache root>/shaders, beside the store's folder.
    return br::shaderstore::ManifestPath();
}

struct ShaderBundleManifest {
    std::mutex mutex;
    bool loaded = false;
    std::unordered_set<std::string> lines;
};

ShaderBundleManifest& GetShaderBundleManifest()
{
    static ShaderBundleManifest manifest;
    return manifest;
}

// Appends the bundle's line the first time a process compiles it. Lines another run wrote are read first, so a line is
// written once per manifest.
void RecordManifestLine(std::string line)
{
    auto& manifest = GetShaderBundleManifest();
    std::scoped_lock lock(manifest.mutex);
    const auto path = ShaderBundleManifestPath();
    if (!manifest.loaded) {
        manifest.loaded = true;
        std::ifstream in(path, std::ios::binary);
        for (std::string existing; std::getline(in, existing);) {
            if (!existing.empty()) manifest.lines.insert(std::move(existing));
        }
    }
    if (!manifest.lines.insert(line).second) return;
    std::ofstream out(path, std::ios::binary | std::ios::app);
    if (out) out << line << '\n';
}

// A request that includes generated code (a define names it) can't be compiled again offline, where it doesn't exist.
bool IncludesGeneratedSource(const std::vector<DxcDefine>& defines)
{
    return std::ranges::any_of(defines, [](const DxcDefine& define) {
        return define.Value && std::wstring_view(define.Value).find(L"generated/") != std::wstring_view::npos;
    });
}

void RecordShaderBundle(const ShaderInfoBundle& info)
{
    if (!IncludesGeneratedSource(info.defines)) RecordManifestLine(SerializeShaderBundle(info));
}

void RecordShaderLibrary(const ShaderLibraryInfo& info, const std::vector<DxcDefine>& defines)
{
    if (!IncludesGeneratedSource(defines)) RecordManifestLine(SerializeShaderLibrary(info, defines));
}

// A generated include a recorded line names that this process does not have: a define whose value is a quoted path under a
// registered include prefix (a material program's MATERIAL_PROGRAM_FILE) whose file is missing. Empty when there is none.
std::string MissingGeneratedInclude(const RecordedShaderBundle& recorded)
{
    const auto prefixes = org::services::ShaderIncludePrefixes();
    for (const auto& define : recorded.bundle.defines) {
        if (!define.Value) continue;
        std::string value = ws2s(define.Value);
        if (value.size() < 3 || value.front() != '"' || value.back() != '"') continue;
        value = value.substr(1, value.size() - 2);
        for (const auto& entry : prefixes) {
            if (!value.starts_with(entry.prefix)) continue;
            std::error_code error;
            if (!std::filesystem::exists(entry.directory / value.substr(entry.prefix.size()), error)) return value;
        }
    }
    return {};
}

// A generated include a recorded line names that a registered check takes: one this build no longer makes
// (br::RegisterRetiredSourceCheck), or one no launch asks for (br::RegisterUnwantedSourceCheck). It is a define whose value is a
// quoted path under a prefix with a check that says so. Empty when there is none. Each file is checked once per object.
class CheckedGeneratedIncludes {
public:
    // `deleted`: include paths taken whatever the checks say (files about to be deleted).
    explicit CheckedGeneratedIncludes(GeneratedSourceChecks& registry, const std::vector<std::string>& deleted = {})
    {
        for (const std::string& include : deleted) m_known.emplace(include, true);
        std::scoped_lock lock(registry.mutex);
        m_checks = registry.checks;
    }

    std::string Find(const RecordedShaderBundle& recorded)
    {
        if (m_checks.empty()) return {};
        const auto prefixes = org::services::ShaderIncludePrefixes();
        for (const auto& define : recorded.bundle.defines) {
            if (!define.Value) continue;
            std::string value = ws2s(define.Value);
            if (value.size() < 3 || value.front() != '"' || value.back() != '"') continue;
            value = value.substr(1, value.size() - 2);
            for (const auto& [prefix, check] : m_checks) {
                if (!value.starts_with(prefix)) continue;
                for (const auto& entry : prefixes) {
                    if (entry.prefix != prefix) continue;
                    if (Taken(value, entry.directory / value.substr(prefix.size()), check)) return value;
                }
            }
        }
        return {};
    }

private:
    bool Taken(const std::string& value, const std::filesystem::path& file, const std::function<bool(const std::filesystem::path&)>& check)
    {
        {
            std::scoped_lock lock(m_mutex);
            if (const auto found = m_known.find(value); found != m_known.end()) return found->second;
        }
        const bool taken = check(file);
        std::scoped_lock lock(m_mutex);
        m_known.emplace(value, taken);
        return taken;
    }

    std::vector<std::pair<std::string, std::function<bool(const std::filesystem::path&)>>> m_checks;
    std::mutex m_mutex;
    std::unordered_map<std::string, bool> m_known;
};

// The library whose slots a recorded library is on; null when it is on its own.
std::unique_ptr<RecordedShaderBundle> RecordedSlotsLibrary(const RecordedShaderBundle& recorded)
{
    if (!recorded.library || !recorded.library->fixedSlots) return nullptr;
    auto source = ParseShaderBundle(std::string(kManifestLibrary) + kManifestField + recorded.library->fixedSlots->source);
    if (!source || !source->library) throw std::runtime_error("a recorded library's slots name no library: " + recorded.library->fixedSlots->source);
    return source;
}

// The include `checked` takes of a recorded line or of the library its slots are from; empty when there is none.
std::string FindWithSlots(CheckedGeneratedIncludes& checked, const RecordedShaderBundle& recorded)
{
    std::string found = checked.Find(recorded);
    if (found.empty()) {
        if (const auto source = RecordedSlotsLibrary(recorded)) found = checked.Find(*source);
    }
    return found;
}

// The lines the replay skipped because no launch was known to ask for them. What the content compile then identifies can turn
// out to be among them: CompileSkippedRecordedShaderBundles takes those. The replay may run beside the content compile, so a line
// is entered here before it is checked a last time.
struct SkippedRecordedLines {
    std::mutex mutex;
    std::unordered_set<std::string> lines;
};

SkippedRecordedLines& GetSkippedRecordedLines()
{
    static SkippedRecordedLines skipped;
    return skipped;
}

// A recorded library compiled as a launch compiles it: one on another library's slots takes them from that library, compiled
// (or read from the store) first. `compile` is PSOManager::CompileShaderLibraryForBackend.
template<typename Compile>
void CompileRecordedLibrary(const RecordedShaderBundle& recorded, const Compile& compile)
{
    ShaderLibraryInfo info = *recorded.library;
    if (const auto source = RecordedSlotsLibrary(recorded)) info.fixedSlots = compile(*source->library, source->bundle.defines).slotNames;
    compile(info, recorded.bundle.defines);
}

std::vector<std::string> ReadCompileManifestLines()
{
    std::vector<std::string> lines;
    std::ifstream in(ShaderBundleManifestPath(), std::ios::binary);
    for (std::string line; std::getline(in, line);) {
        if (!line.empty()) lines.push_back(std::move(line));
    }
    std::ranges::sort(lines);
    lines.erase(std::ranges::unique(lines).begin(), lines.end());
    return lines;
}

} // namespace

PSOManager::RecordedShaderReplay PSOManager::PrecompileRecordedShaderBundles(const std::function<void(std::size_t, std::size_t)>& progress)
{
    const std::vector<std::string> lines = ReadCompileManifestLines();
    std::atomic<std::size_t> completed{ 0 };
    std::atomic<std::size_t> resolved{ 0 };
    std::atomic<std::size_t> failed{ 0 };
    std::atomic<std::size_t> sourceMissing{ 0 };
    std::atomic<std::size_t> retired{ 0 };
    std::atomic<std::size_t> unwanted{ 0 };
    std::string firstRetired, firstUnwanted;
    std::mutex firstMutex;
    CheckedGeneratedIncludes retiredIncludes(GetRetiredSourceChecks());
    CheckedGeneratedIncludes unwantedIncludes(GetUnwantedSourceChecks());
    {
        auto& skipped = GetSkippedRecordedLines();
        std::scoped_lock lock(skipped.mutex);
        skipped.lines.clear();
    }
    std::vector<uint8_t> keep(lines.size(), 0);
    const auto compileLibrary = [this](const ShaderLibraryInfo& info, const std::vector<DxcDefine>& defines) {
        return CompileShaderLibraryForBackend(info, defines, rhi::Backend::D3D12);
    };
    // The libraries others take their slots from, each once and first: the workers below then read them from the store.
    {
        std::unordered_set<std::string> sources;
        for (std::size_t index = 0; index < lines.size(); ++index) {
            const auto recorded = ParseShaderBundle(lines[index]);
            if (!recorded || !recorded->library || !recorded->library->fixedSlots || !sources.insert(recorded->library->fixedSlots->source).second) continue;
            try {
                const auto source = RecordedSlotsLibrary(*recorded);
                // A skipped line's slot library is not compiled either: only the lines on its slots would read it.
                if (MissingGeneratedInclude(*source).empty() && FindWithSlots(retiredIncludes, *recorded).empty() &&
                    FindWithSlots(unwantedIncludes, *recorded).empty())
                    compileLibrary(*source->library, source->bundle.defines);
            }
            catch (const std::exception&) {
                // The lines on its slots fail with it below, and are dropped.
            }
        }
    }
    // Ray tracing libraries first: a closest hit with its material program inlined is the longest compile here (one to three
    // minutes under load), and started last it ran alone after every other line was done. Each lane takes the next line in that
    // order until none is left, so a lane that drew a long compile holds no other line back.
    std::vector<std::size_t> order;
    order.reserve(lines.size());
    for (std::size_t index = 0; index < lines.size(); ++index) order.push_back(index);
    const std::string libraryLine = std::string(kManifestLibrary) + kManifestField;
    std::ranges::stable_partition(order, [&](std::size_t index) { return lines[index].starts_with(libraryLine); });
    const auto replayLine = [&](std::size_t index) {
        const auto recorded = ParseShaderBundle(lines[index]);
        std::string retiredInclude, unwantedInclude;
        if (recorded) {
            retiredInclude = FindWithSlots(retiredIncludes, *recorded);
            if (retiredInclude.empty()) unwantedInclude = FindWithSlots(unwantedIncludes, *recorded);
            if (!unwantedInclude.empty()) {
                auto& skipped = GetSkippedRecordedLines();
                {
                    std::scoped_lock lock(skipped.mutex);
                    skipped.lines.insert(lines[index]);
                }
                // Wanted since, by a content compile that has already taken the skipped lines: then nobody else compiles this one.
                CheckedGeneratedIncludes now(GetUnwantedSourceChecks());
                unwantedInclude = FindWithSlots(now, *recorded);
                if (unwantedInclude.empty()) {
                    std::scoped_lock lock(skipped.mutex);
                    skipped.lines.erase(lines[index]);
                }
            }
        }
        if (!retiredInclude.empty()) {
            // Recorded by a build whose generated files this one never names (another generator version's program, or a dispatch
            // over one): no launch of this build requests it. Kept in the manifest for the offline compile's renames of known
            // programs, which read it; PruneRetiredRecordedShaderBundles drops it after them.
            keep[index] = 1;
            if (retired.fetch_add(1, std::memory_order_relaxed) == 0u) {
                std::scoped_lock lock(firstMutex);
                firstRetired = retiredInclude;
            }
        }
        else if (!unwantedInclude.empty()) {
            // Recorded by a launch whose program no launch is known to ask for any more: another text of a program this build
            // names differently, or one neither the program-set archive, a usage file nor a recent launch names. Kept: the renames
            // read it, CompileSkippedRecordedShaderBundles compiles it when the content turns out to give it, and it goes with
            // its file (PruneRetiredRecordedShaderBundles).
            keep[index] = 1;
            if (unwanted.fetch_add(1, std::memory_order_relaxed) == 0u) {
                std::scoped_lock lock(firstMutex);
                firstUnwanted = unwantedInclude;
            }
        }
        else if (recorded) {
            std::string missing = MissingGeneratedInclude(*recorded);
            if (missing.empty()) {
                if (const auto source = RecordedSlotsLibrary(*recorded)) missing = MissingGeneratedInclude(*source);
            }
            if (!missing.empty()) {
                // Generated by a runtime that did not leave its source here, or deleted since (an earlier dispatch over the
                // programs). Kept: it may be the only line of its pass, and the offline compile's recompiles with a new dispatch
                // or a renamed program read it; PruneRetiredRecordedShaderBundles drops it after them.
                keep[index] = 1;
                sourceMissing.fetch_add(1, std::memory_order_relaxed);
                spdlog::info("Recorded shader bundle not compiled: its generated source '{}' is not here (not archived)", missing);
            }
            else {
                try {
                    if (recorded->library) CompileRecordedLibrary(*recorded, compileLibrary);
                    else CompileShadersForBackend(recorded->bundle, rhi::Backend::D3D12);
                    keep[index] = 1;
                    resolved.fetch_add(1, std::memory_order_relaxed);
                }
                catch (const std::exception& error) {
                    // A shader since renamed or removed, or a recipe that no longer compiles: dropped from the manifest.
                    failed.fetch_add(1, std::memory_order_relaxed);
                    spdlog::warn("Recorded shader bundle no longer compiles, dropped: {}", error.what());
                }
            }
        }
        const auto done = completed.fetch_add(1, std::memory_order_relaxed) + 1;
        if (progress) progress(done, order.size());
    };
    std::atomic<std::size_t> next{ 0 };
    const std::size_t lanes = (std::min)(order.size(), std::size_t{ 4 } * (std::max)(1u, std::thread::hardware_concurrency()));
    TaskSchedulerManager::GetInstance().ParallelFor("PSOManager::PrecompileRecordedShaderBundles", lanes, [&](std::size_t) {
        for (std::size_t taken = next.fetch_add(1, std::memory_order_relaxed); taken < order.size(); taken = next.fetch_add(1, std::memory_order_relaxed))
            replayLine(order[taken]);
    });
    // Keeps what compiled, and whatever the runtime recorded meanwhile: lines of the file that this replay did not start from.
    auto& manifest = GetShaderBundleManifest();
    std::scoped_lock lock(manifest.mutex);
    std::vector<std::string> kept = ReadCompileManifestLines();
    std::erase_if(kept, [&](const std::string& line) { return std::ranges::binary_search(lines, line); });
    for (std::size_t index = 0; index < lines.size(); ++index) {
        if (keep[index]) kept.push_back(lines[index]);
    }
    manifest.loaded = true;
    manifest.lines.clear();
    std::ofstream out(ShaderBundleManifestPath(), std::ios::binary | std::ios::trunc);
    for (std::string& line : kept) {
        out << line << '\n';
        manifest.lines.insert(std::move(line));
    }
    if (retired.load() != 0u) {
        spdlog::info("Compile manifest replay: {} of {} recorded lines skipped: they name generated files this build no longer makes (such as '{}')",
            retired.load(), lines.size(), firstRetired);
    }
    if (unwanted.load() != 0u) {
        spdlog::info("Compile manifest replay: {} of {} recorded lines skipped: they name generated files no launch is known to ask for (such as '{}')",
            unwanted.load(), lines.size(), firstUnwanted);
    }
    return { resolved.load(), sourceMissing.load(), failed.load(), retired.load(), unwanted.load() };
}

namespace {

// Makes a store request a lookup: a miss fails, compiles nothing and is not remembered.
class StoredOnlyShaderBuild final : public org::services::ShaderVariantBuild {
public:
    org::services::ShaderPreprocessOutput Preprocess(const std::string*, org::services::ShaderIncludeTracker&) override {
        org::services::ShaderPreprocessOutput output;
        output.transientFailure = true;
        return output;
    }
    org::services::ShaderCompileOutput Compile(const std::string*, const org::services::ShaderPreprocessOutput&, org::services::ShaderIncludeTracker&) override {
        org::services::ShaderCompileOutput output;
        output.transientFailure = true;
        return output;
    }
};

// A compute bundle's DXIL as the store holds it for the sources as they are now; empty when it has none.
std::vector<std::byte> FindStoredComputeBytecode(const ShaderInfoBundle& info)
{
    const uint8_t format = GetShaderStoreFormat(rhi::Backend::D3D12);
    const ShaderStoreKeys keys = MakeShaderStoreKeys(BundleStoreSlots(info), info.defines, format, false, info.enableDebugInfo, info.warningsAsErrors);
    StoredOnlyShaderBuild build;
    org::services::ShaderVariantRequest request;
    request.variantKey = keys.variant;
    request.compileConfigKey = keys.config;
    request.format = format;
    request.rootBytes = std::as_bytes(std::span(keys.recipe));
    request.hasRootBytes = true;
    request.build = &build;
    request.fact = [prefixes = org::services::ShaderIncludePrefixes()](std::string_view name) {
        return org::services::ShaderIncludePrefixFact(name, prefixes, br::shaderstore::SourceRoot());
    };
    const auto result = br::shaderstore::Store().Resolve(request);
    br::shaderstore::BundleArtifact artifact;
    if (result.outcome != org::services::ShaderStoreOutcome::Hit || !br::shaderstore::DecodeBundle(result.binary, artifact) ||
        artifact.stages.size() != 1) return {};
    return std::move(artifact.stages.front().bytecode);
}

} // namespace

PSOManager::RecordedPipelineBuild PSOManager::BuildRecordedComputePipelines(std::size_t minimumBytecode, std::size_t threads, std::chrono::seconds budget)
{
    const auto deadline = std::chrono::steady_clock::now() + budget;
    struct Candidate {
        std::string name;
        std::string entry;
        std::vector<std::byte> bytecode;
    };
    std::vector<Candidate> candidates;
    std::unordered_set<uint64_t> seen; // Variants can share one bytecode.
    std::mutex mutex;
    std::atomic<std::size_t> notStored{ 0 };
    const std::vector<std::string> lines = ReadCompileManifestLines();
    CheckedGeneratedIncludes retiredIncludes(GetRetiredSourceChecks());
    CheckedGeneratedIncludes unwantedIncludes(GetUnwantedSourceChecks());
    auto& scheduler = TaskSchedulerManager::GetInstance();
    scheduler.ParallelFor("PSOManager::BuildRecordedComputePipelines::Read", lines.size(), [&](std::size_t index) {
        try {
            const auto recorded = ParseShaderBundle(lines[index]);
            if (!recorded || recorded->library || !recorded->bundle.computeShader) return;
            if (!retiredIncludes.Find(*recorded).empty() || !unwantedIncludes.Find(*recorded).empty()) return;
            Candidate candidate;
            candidate.bytecode = FindStoredComputeBytecode(recorded->bundle);
            if (candidate.bytecode.empty()) {
                notStored.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            if (candidate.bytecode.size() < minimumBytecode) return;
            candidate.entry = ws2s(recorded->bundle.computeShader->entryPoint);
            candidate.name = ws2s(recorded->bundle.computeShader->filename) + ":" + candidate.entry;
            const uint64_t hash = HashBytesStable(candidate.bytecode.data(), candidate.bytecode.size());
            std::scoped_lock lock(mutex);
            if (seen.insert(hash).second) candidates.push_back(std::move(candidate));
        }
        catch (const std::exception&) {
            notStored.fetch_add(1, std::memory_order_relaxed);
        }
    });
    // Size is the best guess at the driver's time. Longest first, so none starts last and runs alone.
    std::ranges::sort(candidates, std::ranges::greater{}, [](const Candidate& candidate) { return candidate.bytecode.size(); });

    std::atomic<std::size_t> next{ 0 }, created{ 0 }, failed{ 0 }, left{ 0 };
    const auto layout = GetComputeRootSignature().GetHandle();
    const std::size_t lanes = (std::min)(candidates.size(), (std::max)(std::size_t{ 1 }, threads));
    scheduler.ParallelFor("PSOManager::BuildRecordedComputePipelines", lanes, [&](std::size_t) {
        auto device = DeviceManager::GetInstance().GetDevice();
        for (std::size_t index = next.fetch_add(1); index < candidates.size(); index = next.fetch_add(1)) {
            if (std::chrono::steady_clock::now() >= deadline) {
                left.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            const Candidate& candidate = candidates[index];
            // The stream BuildComputePipeline makes: the driver's cache is keyed by what it is given.
            rhi::SubobjLayout soLayout{ layout };
            rhi::SubobjShader soCS{ rhi::ShaderStage::Compute,
                rhi::ShaderBinary{ candidate.bytecode.data(), static_cast<uint32_t>(candidate.bytecode.size()) }, candidate.entry };
            const rhi::PipelineStreamItem items[] = { rhi::Make(soLayout), rhi::Make(soCS) };
            rhi::PipelinePtr pso;
            const auto start = std::chrono::steady_clock::now();
            if (Failed(device.CreatePipeline(items, static_cast<uint32_t>(std::size(items)), pso))) {
                failed.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            created.fetch_add(1, std::memory_order_relaxed);
            br::LogSlowPipeline(candidate.name, start, candidate.bytecode.size());
        }
    });
    return { created.load(), failed.load(), notStored.load(), left.load() };
}

std::size_t PSOManager::CompileSkippedRecordedShaderBundles()
{
    std::vector<std::string> wanted;
    {
        CheckedGeneratedIncludes unwantedIncludes(GetUnwantedSourceChecks());
        auto& skipped = GetSkippedRecordedLines();
        std::scoped_lock lock(skipped.mutex);
        std::erase_if(skipped.lines, [&](const std::string& line) {
            const auto recorded = ParseShaderBundle(line);
            if (!recorded || !FindWithSlots(unwantedIncludes, *recorded).empty()) return false;
            wanted.push_back(line);
            return true;
        });
    }
    std::ranges::sort(wanted);
    std::atomic<std::size_t> compiled{ 0 };
    const auto compileLibrary = [this](const ShaderLibraryInfo& info, const std::vector<DxcDefine>& defines) {
        return CompileShaderLibraryForBackend(info, defines, rhi::Backend::D3D12);
    };
    TaskSchedulerManager::GetInstance().ParallelFor("PSOManager::CompileSkippedRecordedShaderBundles", wanted.size(), [&](std::size_t index) {
        const auto recorded = ParseShaderBundle(wanted[index]);
        if (!recorded || !MissingGeneratedInclude(*recorded).empty()) return;
        try {
            if (recorded->library) CompileRecordedLibrary(*recorded, compileLibrary);
            else CompileShadersForBackend(recorded->bundle, rhi::Backend::D3D12);
            compiled.fetch_add(1, std::memory_order_relaxed);
        }
        catch (const std::exception& error) {
            // Stays in the manifest; the next replay drops it if it still does not compile.
            spdlog::warn("Recorded shader bundle does not compile: {}", error.what());
        }
    });
    if (!wanted.empty()) spdlog::info("Compile manifest replay: {} skipped lines compiled after all: the content gives their programs", compiled.load());
    return compiled.load();
}

std::size_t PSOManager::PruneRetiredRecordedShaderBundles(const std::vector<std::string>& deletedIncludes)
{
    CheckedGeneratedIncludes retiredIncludes(GetRetiredSourceChecks(), deletedIncludes);
    auto& manifest = GetShaderBundleManifest();
    std::scoped_lock lock(manifest.mutex);
    std::vector<std::string> lines;
    {
        std::ifstream in(ShaderBundleManifestPath(), std::ios::binary);
        for (std::string line; std::getline(in, line);) {
            if (!line.empty()) lines.push_back(std::move(line));
        }
    }
    std::size_t pruned = 0;
    std::erase_if(lines, [&](const std::string& line) {
        const auto recorded = ParseShaderBundle(line);
        if (!recorded) return false;
        // Names a file this build no longer makes or one that is not here (a runtime that generates it again records the line again).
        const auto gone = [&](const RecordedShaderBundle& bundle) {
            return !retiredIncludes.Find(bundle).empty() || !MissingGeneratedInclude(bundle).empty();
        };
        bool retired = gone(*recorded);
        if (!retired) {
            if (const auto source = RecordedSlotsLibrary(*recorded)) retired = gone(*source);
        }
        pruned += retired ? 1u : 0u;
        return retired;
    });
    if (pruned == 0u) return 0u;
    manifest.loaded = true;
    manifest.lines.clear();
    std::ofstream out(ShaderBundleManifestPath(), std::ios::binary | std::ios::trunc);
    for (const std::string& line : lines) {
        out << line << '\n';
        manifest.lines.insert(line);
    }
    spdlog::info("Compile manifest: {} recorded lines dropped: they name generated files this build no longer makes, that nothing uses, or that are not here", pruned);
    return pruned;
}

std::size_t PSOManager::PrecompileRecordedShaderBundlesWithDefine(const std::wstring& name, const std::wstring& value)
{
    std::vector<std::unique_ptr<RecordedShaderBundle>> bundles;
    {
        std::unordered_set<std::string> seen;
        std::ifstream in(ShaderBundleManifestPath(), std::ios::binary);
        for (std::string line; std::getline(in, line);) {
            if (line.empty()) continue;
            auto recorded = ParseShaderBundle(line);
            if (!recorded) continue;
            bool named = false;
            for (std::size_t index = 0; index < recorded->bundle.defines.size(); ++index) {
                auto& define = recorded->bundle.defines[index];
                if (!define.Name || name != define.Name) continue;
                // The define's strings are recorded->strings[2i], [2i + 1] (ParseManifestDefines).
                recorded->strings[index * 2 + 1] = value;
                define.Value = recorded->strings[index * 2 + 1].c_str();
                named = true;
            }
            if (!named) continue;
            const std::string key = recorded->library ? SerializeShaderLibrary(*recorded->library, recorded->bundle.defines)
                                                      : SerializeShaderBundle(recorded->bundle);
            if (seen.insert(key).second) bundles.push_back(std::move(recorded));
        }
    }
    std::atomic<std::size_t> compiled{ 0 };
    const auto compileLibrary = [this](const ShaderLibraryInfo& info, const std::vector<DxcDefine>& defines) {
        return CompileShaderLibraryForBackend(info, defines, rhi::Backend::D3D12);
    };
    TaskSchedulerManager::GetInstance().ParallelFor("PSOManager::PrecompileRecordedShaderBundlesWithDefine", bundles.size(), [&](std::size_t index) {
        const auto& recorded = *bundles[index];
        try {
            if (recorded.library) CompileRecordedLibrary(recorded, compileLibrary);
            else CompileShadersForBackend(recorded.bundle, rhi::Backend::D3D12);
            compiled.fetch_add(1, std::memory_order_relaxed);
        }
        catch (const std::exception& error) {
            spdlog::warn("Recorded shader bundle does not compile with {}={}: {}", ws2s(name), ws2s(value), error.what());
        }
    });
    return compiled.load();
}

std::size_t PSOManager::PrecompileRecordedShaderBundlesRenamingDefines(
    const std::map<std::pair<std::wstring, std::wstring>, std::wstring>& renames)
{
    std::vector<std::unique_ptr<RecordedShaderBundle>> bundles;
    if (renames.empty()) return 0;
    {
        std::unordered_set<std::string> seen;
        std::ifstream in(ShaderBundleManifestPath(), std::ios::binary);
        for (std::string line; std::getline(in, line);) {
            if (line.empty()) continue;
            auto recorded = ParseShaderBundle(line);
            if (!recorded) continue;
            bool renamed = false;
            for (std::size_t index = 0; index < recorded->bundle.defines.size(); ++index) {
                auto& define = recorded->bundle.defines[index];
                if (!define.Name || !define.Value) continue;
                const auto found = renames.find({ std::wstring(define.Name), std::wstring(define.Value) });
                if (found == renames.end()) continue;
                // The define's strings are recorded->strings[2i], [2i + 1] (ParseManifestDefines).
                recorded->strings[index * 2 + 1] = found->second;
                define.Value = recorded->strings[index * 2 + 1].c_str();
                renamed = true;
            }
            if (!renamed) continue;
            const std::string key = recorded->library ? SerializeShaderLibrary(*recorded->library, recorded->bundle.defines)
                                                      : SerializeShaderBundle(recorded->bundle);
            if (seen.insert(key).second) bundles.push_back(std::move(recorded));
        }
    }
    std::atomic<std::size_t> compiled{ 0 };
    const auto compileLibrary = [this](const ShaderLibraryInfo& info, const std::vector<DxcDefine>& defines) {
        return CompileShaderLibraryForBackend(info, defines, rhi::Backend::D3D12);
    };
    TaskSchedulerManager::GetInstance().ParallelFor("PSOManager::PrecompileRecordedShaderBundlesRenamingDefines", bundles.size(), [&](std::size_t index) {
        const auto& recorded = *bundles[index];
        try {
            if (recorded.library) CompileRecordedLibrary(recorded, compileLibrary);
            else CompileShadersForBackend(recorded.bundle, rhi::Backend::D3D12);
            compiled.fetch_add(1, std::memory_order_relaxed);
        }
        catch (const std::exception& error) {
            spdlog::warn("Recorded shader bundle does not compile with its renamed program: {}", error.what());
        }
    });
    return compiled.load();
}

std::size_t PSOManager::PrecompileRecordedShaderBundlesWithLeadingDefines(const std::vector<std::pair<std::wstring, std::wstring>>& defines,
    const std::function<bool(const ShaderInfo& compute)>& select)
{
    return PrecompileRecordedShaderBundlesWithAddedDefines(defines, select, true, nullptr);
}

std::size_t PSOManager::PrecompileRecordedShaderBundlesWithTrailingDefines(const std::vector<std::pair<std::wstring, std::wstring>>& defines,
    const std::function<bool(const ShaderInfo& compute)>& select, std::size_t* alreadyRecorded)
{
    return PrecompileRecordedShaderBundlesWithAddedDefines(defines, select, false, alreadyRecorded);
}

std::size_t PSOManager::PrecompileRecordedShaderBundlesWithAddedDefines(const std::vector<std::pair<std::wstring, std::wstring>>& defines,
    const std::function<bool(const ShaderInfo& compute)>& select, bool leading, std::size_t* alreadyRecorded)
{
    std::vector<std::unique_ptr<RecordedShaderBundle>> bundles;
    std::unordered_set<std::string> recordedBundles; // every recorded compute bundle, as serialized, for alreadyRecorded
    {
        std::unordered_set<std::string> seen;
        std::ifstream in(ShaderBundleManifestPath(), std::ios::binary);
        for (std::string line; std::getline(in, line);) {
            if (line.empty()) continue;
            auto recorded = ParseShaderBundle(line);
            if (alreadyRecorded && recorded && !recorded->library && recorded->bundle.computeShader)
                recordedBundles.insert(SerializeShaderBundle(recorded->bundle));
            if (!recorded || recorded->library || !recorded->bundle.computeShader || !select(*recorded->bundle.computeShader)) continue;
            // The define's strings are recorded->strings[2i], [2i + 1] (ParseManifestDefines): rebuilt with the new ones first or last.
            // A recorded bundle that already names one of the added defines (a launch's earlier coverage dispatch, whose generated
            // file this preprocess may no longer write) takes the new values in their place (D148: a pass that only ever ran with a
            // dispatch, such as RtSubsurfaceTraceCS, had no line without it and compiled at the next launch after a new dispatch).
            const auto added = [&](const wchar_t* name) {
                return name && std::ranges::any_of(defines, [&](const auto& define) { return define.first == name; });
            };
            std::vector<std::wstring> strings;
            strings.reserve((defines.size() + recorded->bundle.defines.size()) * 2);
            const auto addNew = [&] {
                for (const auto& [name, value] : defines) {
                    strings.push_back(name);
                    strings.push_back(value);
                }
            };
            if (leading) addNew();
            for (std::size_t index = 0; index < recorded->bundle.defines.size(); ++index) {
                if (added(recorded->bundle.defines[index].Name)) continue;
                strings.push_back(recorded->strings[index * 2]);
                strings.push_back(recorded->strings[index * 2 + 1]);
            }
            if (!leading) addNew();
            recorded->strings = std::move(strings);
            recorded->bundle.defines.clear();
            for (std::size_t index = 0; index * 2 < recorded->strings.size(); ++index)
                recorded->bundle.defines.push_back({ recorded->strings[index * 2].c_str(), recorded->strings[index * 2 + 1].c_str() });
            if (seen.insert(SerializeShaderBundle(recorded->bundle)).second) bundles.push_back(std::move(recorded));
        }
    }
    if (alreadyRecorded) {
        *alreadyRecorded = 0;
        for (const auto& bundle : bundles) *alreadyRecorded += recordedBundles.contains(SerializeShaderBundle(bundle->bundle)) ? 1u : 0u;
    }
    std::atomic<std::size_t> compiled{ 0 };
    TaskSchedulerManager::GetInstance().ParallelFor("PSOManager::PrecompileRecordedShaderBundlesWithAddedDefines", bundles.size(), [&](std::size_t index) {
        try {
            CompileShadersForBackend(bundles[index]->bundle, rhi::Backend::D3D12);
            compiled.fetch_add(1, std::memory_order_relaxed);
        }
        catch (const std::exception& error) {
            spdlog::warn("Recorded shader bundle {} does not compile with its added defines: {}",
                ws2s(bundles[index]->bundle.computeShader->filename), error.what());
        }
    });
    return compiled.load();
}

ShaderBundle PSOManager::CompileShaders(const ShaderInfoBundle& info) {
	return CompileShadersForBackend(info, DeviceManager::GetInstance().GetBackend());
}

ShaderBundle PSOManager::CompileShadersForBackend(const ShaderInfoBundle& info, rhi::Backend backend) {
	if (backend == rhi::Backend::Null)
		throw std::runtime_error("Shader compilation requested for an unavailable backend");
	const uint8_t format = GetShaderStoreFormat(backend);
	const bool emitSpirv = format == br::shaderstore::kFormatBundleSpirv;
    if (info.vertexShader && info.meshShader)
		throw std::runtime_error("Cannot compile both vertex and mesh shaders in the same bundle");
	if (info.computeShader && (info.meshShader || info.amplificationShader || info.vertexShader || info.pixelShader))
		throw std::runtime_error("Cannot compile compute shader with other shader types in the same bundle");
	if (backend == rhi::Backend::D3D12) RecordShaderBundle(info);

	// The order the stages were always preprocessed and compiled in.
	std::vector<PSOManagerShaderBuild::Slot> slots = BundleStoreSlots(info);
	if (slots.empty()) throw std::runtime_error("Shader compilation requested for a bundle with no stages");

	const ShaderStoreKeys keys = MakeShaderStoreKeys(slots, info.defines, format, false, info.enableDebugInfo, info.warningsAsErrors);
	PSOManagerShaderBuild build(*this, std::move(slots), info.defines, emitSpirv, false);
	const StoredShaders stored = ResolveThroughShaderStore(keys, build, format);
	ShaderBundle bundle = MakeShaderBundle(DecodeStoredShaders(stored, keys.label), pUtils.Get());
	bundle.storeKeyHigh = stored.storedKey.high;
	bundle.storeKeyLow = stored.storedKey.low;
	return bundle;
}

ShaderBundle PSOManager::CompileShaders(const ShaderInfoBundle& info, org::BackendInstanceId backendInstance) {
	const auto& devices = DeviceManager::GetInstance();
	const rhi::Backend backend = backendInstance == org::BackendInstanceId::Primary
		? devices.GetBackend() : devices.GetPeerBackend();
	if (backend == rhi::Backend::Null) {
		throw std::runtime_error("Shader compilation requested for an unavailable backend instance");
	}
	return CompileShadersForBackend(info, backend);
}

ShaderBundle PSOManager::CompileShadersForPipelineLibrary(const ShaderInfoBundle& info, org::BackendInstanceId backendInstance, bool bypassCache) {
	// A reload reads the source files again; the store then answers only if none of them changed.
	if (!bypassCache) return CompileShaders(info, backendInstance);
	ScopedShaderReload reload;
	return CompileShaders(info, backendInstance);
}

// for string delimiter
std::vector<std::string> split(std::string s, std::string delimiter) {
    size_t pos_start = 0, pos_end, delim_len = delimiter.length();
    std::string token;
    std::vector<std::string> res;

    while ((pos_end = s.find(delimiter, pos_start)) != std::string::npos) {
        token = s.substr(pos_start, pos_end - pos_start);
        pos_start = pos_end + delim_len;
        res.push_back(token);
    }

    res.push_back(s.substr(pos_start));
    return res;
}
void PSOManager::CompileShader(
    const std::wstring& filename,
    const std::wstring& entryPoint, 
    const std::wstring& target, 
	const DxcBuffer& ppBuffer,
    std::vector<DxcDefine> defines,
    bool emitSpirv,
    Microsoft::WRL::ComPtr<ID3DBlob>& outBlob)
{
    const auto shaderDir = br::shaderstore::SourceRoot() / L"shaders";

    ShaderCompileOptions opts;
    opts.entryPoint = entryPoint;
    opts.target = target;
    opts.defines = std::move(defines);
    opts.emitSpirv = emitSpirv;
#if WRITE_DEBUG_FILES
    opts.enableDebugInfo = !OmitsDebugInfo(opts.defines);
#endif
    opts.warningsAsErrors = true;

    std::vector<std::wstring> ownedArgs;
    auto args = BuildArguments(opts, shaderDir, ownedArgs);

    ComPtr<IDxcIncludeHandler> includeHandler;
    HRESULT hr = pUtils->CreateDefaultIncludeHandler(&includeHandler);
    if (FAILED(hr)) {
        spdlog::error("Failed to create include handler.");
        ThrowIfFailed(hr);
        return;
    }
    auto result = InvokeCompile(ppBuffer, args, includeHandler.Get(), filename, entryPoint, target);

    auto obj = ExtractObject(result.Get(), filename, opts.enableDebugInfo);
    ThrowIfFailed(obj.As(&outBlob));
    DumpCompiledShader(filename, entryPoint, ppBuffer, args, obj.Get(), emitSpirv);

    // Only a real compile comes here: a stored shader was checked when it was built. DXIL only.
    if (!emitSpirv && target.starts_with(L"cs_")) {
        const std::span<const std::byte> dxil(static_cast<const std::byte*>(obj->GetBufferPointer()), obj->GetBufferSize());
        if (const std::string warning = org::services::ComputeLocalArrayWarning(dxil, ws2s(filename), ws2s(entryPoint)); !warning.empty()) {
            spdlog::warn("{}", warning);
        }
    }
}

void PSOManager::DumpCompiledShader(
    const std::wstring& filename,
    const std::wstring& entryPoint,
    const DxcBuffer& source,
    const std::vector<LPCWSTR>& args,
    IDxcBlob* object,
    bool emitSpirv)
{
    const std::filesystem::path* directory = ShaderDumpDirectory();
    if (!directory) {
        return;
    }

    std::string argumentText;
    for (LPCWSTR argument : args) {
        argumentText += argument ? ws2s(argument) : std::string{};
        argumentText += '\n';
    }
    const std::string_view sourceText(static_cast<const char*>(source.Ptr), source.Size);
    uint64_t hash = std::hash<std::string_view>{}(sourceText);
    util::hash_combine_u64(hash, std::hash<std::string>{}(argumentText));

    const std::string base = std::format(
        "{}.{}.{:016X}",
        org::PathText(std::filesystem::path(filename).stem()),
        ws2s(entryPoint),
        hash);
    const auto dumpFile = [stem = *directory / org::PathFromText(base)](const char* suffix) { auto file = stem; file += suffix; return file; };
    std::ofstream(dumpFile(".hlsl"), std::ios::binary).write(sourceText.data(), sourceText.size());
    std::ofstream(dumpFile(".args.txt"), std::ios::binary) << argumentText;

    if (!emitSpirv && object) {
        const DxcBuffer objectBuffer{ object->GetBufferPointer(), object->GetBufferSize(), 0 };
        ComPtr<IDxcResult> disassembly;
        ComPtr<IDxcBlobUtf8> text;
        if (SUCCEEDED(pCompiler->Disassemble(&objectBuffer, IID_PPV_ARGS(disassembly.GetAddressOf())))
            && SUCCEEDED(disassembly->GetOutput(DXC_OUT_DISASSEMBLY, IID_PPV_ARGS(text.GetAddressOf()), nullptr))
            && text) {
            std::ofstream(dumpFile(".dxil.txt"), std::ios::binary)
                .write(text->GetStringPointer(), text->GetStringLength());
        }
    }
    spdlog::info("Shader dump: {}", org::PathText(dumpFile("")));
}

std::vector<LPCWSTR> PSOManager::BuildArguments(
    const ShaderCompileOptions& opts,
    const std::filesystem::path& shaderDir,
    std::vector<std::wstring>& ownedArgs)
{
    std::vector<LPCWSTR> args;
    ownedArgs.reserve(opts.defines.size() + 16u); // args keeps c_str() pointers into ownedArgs: never reallocate

	if (opts.entryPoint != L"") { // SM 6.8 libraries don't have entry points
        args.push_back(L"-E"); args.push_back(opts.entryPoint.c_str());
    }
    args.push_back(L"-T"); args.push_back(opts.target.c_str());
    // Ray payloads use no access qualifiers: the descriptor name preprocessor can't parse them.
    if (opts.target.starts_with(L"lib_6_10")) {
        args.push_back(L"-disable-payload-qualifiers");
    }

    args.push_back(L"-D");
    args.push_back(opts.emitSpirv ? L"BASICRENDERER_SHADER_API_VULKAN=1" : L"BASICRENDERER_SHADER_API_DX12=1");

    if (opts.emitSpirv) {
        std::vector<std::wstring> spirvArgs;
        rhi::AppendVulkanDxcSpirvArguments(spirvArgs);
        for (auto& arg : spirvArgs) {
            ownedArgs.push_back(std::move(arg));
            args.push_back(ownedArgs.back().c_str());
        }
    }

    if (opts.warningsAsErrors)
        args.push_back(DXC_ARG_WARNINGS_ARE_ERRORS);

    if (opts.enableDebugInfo) {
        args.push_back(DXC_ARG_DEBUG);
        args.push_back(DXC_ARG_DEBUG_NAME_FOR_SOURCE);
        // Keep source associations in the shader container so GPU-Reshape can resolve
        // filenames/lines without relying solely on external PDB recovery.
        args.push_back(L"-Qembed_debug");
        args.push_back(L"-Qsource_in_debug_module");
        //args.push_back(DXC_ARG_SKIP_OPTIMIZATIONS);
    }

    for (auto& def : opts.defines) { 
        args.push_back(L"-D");
        if (def.Value && def.Value[0] != L'\0') {
            ownedArgs.emplace_back(def.Name);
            ownedArgs.back().push_back(L'=');
            ownedArgs.back().append(def.Value);
            args.push_back(ownedArgs.back().c_str());
        }
        else {
            args.push_back(def.Name);
        }
    }

    // always include shaders folder
    args.push_back(L"-I");
    args.push_back(shaderDir.c_str());
    // DXC's default include handler does not reliably preserve the including
    // file's directory for nested includes through an MO2 virtual path.
    // Make the shared include directory explicit so cbuffers.hlsli can resolve
    // siblings such as structs.hlsli.
    ownedArgs.push_back((shaderDir / L"include").wstring());
    args.push_back(L"-I");
    args.push_back(ownedArgs.back().c_str());

    return args;
}

ComPtr<IDxcResult> PSOManager::InvokeCompile(
    const DxcBuffer& src,
    std::vector<LPCWSTR>& arguments,
    IDxcIncludeHandler* includeHandler,
    const std::wstring& filename,
    const std::wstring& entryPoint,
    const std::wstring& target)
{
    ComPtr<IDxcResult> result;
    const HRESULT compileHr = pCompiler->Compile(
        &src,
        arguments.data(),
        (UINT)arguments.size(),
        includeHandler,
        IID_PPV_ARGS(result.GetAddressOf())
    );

    auto formatHResult = [](HRESULT value) {
        std::ostringstream stream;
        stream << "0x"
            << std::uppercase
            << std::hex
            << std::setw(8)
            << std::setfill('0')
            << static_cast<uint32_t>(value);
        return stream.str();
        };

    auto formatArguments = [&]() {
        std::ostringstream stream;
        for (size_t i = 0; i < arguments.size(); ++i) {
            if (i != 0) {
                stream << ' ';
            }

            const std::string argument = arguments[i] ? ws2s(arguments[i]) : "<null>";
            stream << std::quoted(argument);
        }
        return stream.str();
        };

    HRESULT statusQueryHr = E_UNEXPECTED;
    HRESULT compileStatus = E_UNEXPECTED;
    HRESULT diagnosticsHr = S_FALSE;
    bool diagnosticsPresent = false;
    std::string diagnostics;

    if (result) {
        statusQueryHr = result->GetStatus(&compileStatus);

        // GetOutput returns E_INVALIDARG when the requested output kind is absent.
        // Check first so successful, diagnostic-free compiles do not generate a
        // misleading failed HRESULT in an attached debugger.
        diagnosticsPresent = result->HasOutput(DXC_OUT_ERRORS) != FALSE;
        if (diagnosticsPresent) {
            ComPtr<IDxcBlobUtf8> diagnosticsBlob;
            diagnosticsHr = result->GetOutput(
                DXC_OUT_ERRORS,
                IID_PPV_ARGS(diagnosticsBlob.GetAddressOf()),
                nullptr);
            if (SUCCEEDED(diagnosticsHr) && diagnosticsBlob && diagnosticsBlob->GetStringLength() != 0) {
                diagnostics.assign(
                    diagnosticsBlob->GetStringPointer(),
                    diagnosticsBlob->GetStringLength());
            }
        }
    }

    const bool compileFailed =
        FAILED(compileHr)
        || !result
        || FAILED(statusQueryHr)
        || FAILED(compileStatus);
    if (compileFailed) {
        std::ostringstream message;
        message
            << "Shader compilation failed for file='" << ws2s(filename)
            << "', entry='" << ws2s(entryPoint)
            << "', target='" << ws2s(target) << "'. "
            << "IDxcCompiler3::Compile=" << formatHResult(compileHr) << "; ";

        if (result) {
            message
                << "IDxcResult::GetStatus=" << formatHResult(statusQueryHr)
                << "; compile status=" << formatHResult(compileStatus) << "; ";

            if (diagnosticsPresent) {
                message << "DXC_OUT_ERRORS GetOutput=" << formatHResult(diagnosticsHr) << "; ";
            }
            else {
                message << "DXC_OUT_ERRORS=not present; ";
            }
        }
        else {
            message << "IDxcResult=<null>; ";
        }

        message << "arguments=" << formatArguments();
        if (!diagnostics.empty()) {
            message << "\nDXC diagnostics:\n" << diagnostics;
        }

        const std::string failureMessage = message.str();
        spdlog::error("{}", failureMessage);
        throw std::runtime_error(failureMessage);
    }

    if (!diagnostics.empty()) {
        spdlog::warn(
            "Shader compiler diagnostics for file='{}', entry='{}', target='{}':\n{}",
            ws2s(filename),
            ws2s(entryPoint),
            ws2s(target),
            diagnostics);
    }

    return result;
}

ComPtr<IDxcBlob> PSOManager::ExtractObject(
    IDxcResult* result,
    const std::wstring& filename,
    bool writeDebugArtifacts)
{
    ComPtr<IDxcBlob> objectBlob;
    ThrowIfFailed(result->GetOutput(
        DXC_OUT_OBJECT,
        IID_PPV_ARGS(objectBlob.GetAddressOf()),
        nullptr));

    if (writeDebugArtifacts) {
        auto exePath = std::filesystem::path(GetExePath());
        auto outDir = exePath / L"CompiledShaders";
        std::filesystem::create_directories(outDir);

        // derive a base name from the suggested pdb path
        ComPtr<IDxcBlobUtf16> pdbPathBlob;
        ComPtr<IDxcBlob>     pdbBlob;
        const HRESULT pdbHr = result->GetOutput(
            DXC_OUT_PDB,
            IID_PPV_ARGS(pdbBlob.GetAddressOf()),
            pdbPathBlob.GetAddressOf());

        if (SUCCEEDED(pdbHr) && pdbBlob && pdbPathBlob) {
            auto suggested = pdbPathBlob->GetStringPointer();
            auto baseName = std::filesystem::path(suggested).stem().wstring();

            WriteDebugArtifacts(result, outDir, baseName);
        }
        else {
            spdlog::debug("Shader compile result for {} did not include separate PDB output; skipping debug artifact write.", ws2s(filename));
        }
    }

    return objectBlob;
}

void PSOManager::WriteDebugArtifacts(
    IDxcResult* result,
    const std::filesystem::path& outDir,
    const std::wstring& baseName)
{
    // write .bin
    ComPtr<IDxcBlob> pdbBlob;
    ComPtr<IDxcBlob> objBlob;
    ThrowIfFailed(result->GetOutput(
        DXC_OUT_PDB, IID_PPV_ARGS(pdbBlob.GetAddressOf()), nullptr));
    ThrowIfFailed(result->GetOutput(
        DXC_OUT_OBJECT, IID_PPV_ARGS(objBlob.GetAddressOf()), nullptr));

    auto write = [&](const std::filesystem::path& path, IDxcBlob* blob) {
        std::ofstream f(path, std::ios::binary);
        if (!f) spdlog::error("Failed to open {} for writing", org::PathText(path));
        else    f.write((char*)blob->GetBufferPointer(), blob->GetBufferSize());
        };

    write(outDir / (baseName + L".bin"), objBlob.Get());
    write(outDir / (baseName + L".pdb"), pdbBlob.Get());
}

void PSOManager::createRootSignature() {

    auto device = DeviceManager::GetInstance().GetDevice();

    rhi::PushConstantRangeDesc pcs[] = {
    { rhi::ShaderStage::All, NumMiscUintRootConstants,          0, 4, rhi::PushConstantRangeType::EmulatedRootConstants },
    { rhi::ShaderStage::All, org::shaderapi::kNumResourceDescriptorIndicesRootConstants, 0, org::shaderapi::kResourceDescriptorIndicesRootParameter, rhi::PushConstantRangeType::EmulatedRootConstants },
    { rhi::ShaderStage::All, org::shaderapi::kNumIndirectCommandSignatureRootConstants, 0, org::shaderapi::kIndirectCommandSignatureRootParameter },
    };

    rhi::SamplerDesc pointClamp = {
        .minFilter = rhi::Filter::Nearest,
        .magFilter = rhi::Filter::Nearest,
        .mipFilter = rhi::MipFilter::Nearest,
        .addressU = rhi::AddressMode::Clamp,
        .addressV = rhi::AddressMode::Clamp,
        .addressW = rhi::AddressMode::Clamp,
    };

    rhi::SamplerDesc linearClamp = {
        .minFilter = rhi::Filter::Linear,
        .magFilter = rhi::Filter::Linear,
        .mipFilter = rhi::MipFilter::Linear,
        .addressU = rhi::AddressMode::Clamp,
        .addressV = rhi::AddressMode::Clamp,
        .addressW = rhi::AddressMode::Clamp,
	};


    rhi::StaticSamplerDesc staticSamplers[] = {
    { .sampler = pointClamp, .visibility = rhi::ShaderStage::All, .set = 0, .binding = 0, .arrayCount = 1 },
    {.sampler = linearClamp, .visibility = rhi::ShaderStage::All, .set = 0, .binding = 1, .arrayCount = 1 }, // fill filter to linear in DX12 map
    };

    auto result = device.CreatePipelineLayout(
        rhi::PipelineLayoutDesc{
            .ranges = {},
            .pushConstants = rhi::Span<rhi::PushConstantRangeDesc>(pcs, std::size(pcs)),
            .staticSamplers = rhi::Span<rhi::StaticSamplerDesc>(staticSamplers, std::size(staticSamplers)),
            .flags = rhi::PipelineLayoutFlags::PF_AllowInputAssembler
        },
        m_layoutGeneration->rootSignature);

    if (Failed(result) || !m_layoutGeneration->rootSignature || !m_layoutGeneration->rootSignature->IsValid()) {
        spdlog::error(
            "Failed to create graphics root signature / pipeline layout: {} ({})",
            rhi::ResultName(result),
            static_cast<uint32_t>(result));
        throw std::runtime_error(
            std::string("Failed to create graphics root signature / pipeline layout: ") +
            rhi::ResultName(result) +
            " (" +
            std::to_string(static_cast<uint32_t>(result)) +
            ")");
    }

    result = device.CreatePipelineLayout(
        rhi::PipelineLayoutDesc{
            .ranges = {},
            .pushConstants = rhi::Span<rhi::PushConstantRangeDesc>(pcs, std::size(pcs)),
            .staticSamplers = rhi::Span<rhi::StaticSamplerDesc>(staticSamplers, std::size(staticSamplers)),
            .flags = rhi::PipelineLayoutFlags::PF_None
        },
        m_layoutGeneration->computeRootSignature);

    if (Failed(result) || !m_layoutGeneration->computeRootSignature || !m_layoutGeneration->computeRootSignature->IsValid()) {
        spdlog::error(
            "Failed to create compute root signature / pipeline layout: {} ({})",
            rhi::ResultName(result),
            static_cast<uint32_t>(result));
        throw std::runtime_error(
            std::string("Failed to create compute root signature / pipeline layout: ") +
            rhi::ResultName(result) +
            " (" +
            std::to_string(static_cast<uint32_t>(result)) +
            ")");
    }

	if (auto peerDevice = DeviceManager::GetInstance().GetPeerDevice()) {
		result = peerDevice.CreatePipelineLayout(
			rhi::PipelineLayoutDesc{
				.ranges = {},
				.pushConstants = rhi::Span<rhi::PushConstantRangeDesc>(pcs, std::size(pcs)),
				.staticSamplers = rhi::Span<rhi::StaticSamplerDesc>(staticSamplers, std::size(staticSamplers)),
				.flags = rhi::PipelineLayoutFlags::PF_AllowInputAssembler },
			m_layoutGeneration->peerRootSignature);
		if (Failed(result) || !m_layoutGeneration->peerRootSignature || !m_layoutGeneration->peerRootSignature->IsValid()) {
			throw std::runtime_error("Failed to create peer graphics pipeline layout");
		}
		result = peerDevice.CreatePipelineLayout(
			rhi::PipelineLayoutDesc{
				.ranges = {},
				.pushConstants = rhi::Span<rhi::PushConstantRangeDesc>(pcs, std::size(pcs)),
				.staticSamplers = rhi::Span<rhi::StaticSamplerDesc>(staticSamplers, std::size(staticSamplers)),
				.flags = rhi::PipelineLayoutFlags::PF_None },
			m_layoutGeneration->peerComputeRootSignature);
		if (Failed(result) || !m_layoutGeneration->peerComputeRootSignature || !m_layoutGeneration->peerComputeRootSignature->IsValid()) {
			throw std::runtime_error("Failed to create peer compute pipeline layout");
		}
		spdlog::info("PSOManager created graphics and compute layouts for the peer backend");
	}
}

std::shared_ptr<const void> PSOManager::CaptureLayoutOwner(rhi::PipelineLayoutHandle layout) const {
    const auto generation = m_layoutGeneration;
    for (const auto* candidate : {&generation->rootSignature, &generation->peerRootSignature,
            &generation->computeRootSignature, &generation->peerComputeRootSignature,
            &generation->debugRootSignature, &generation->environmentConversionRootSignature}) {
        if (*candidate && rhi::HandleEqual<rhi::PipelineLayoutHandle>{}(candidate->Get().GetHandle(), layout)) return generation;
    }
    throw std::invalid_argument("Custom pipeline layout requires explicit lifetime ownership");
}

const rhi::PipelineLayout& PSOManager::GetRootSignature() {
	if (!m_layoutGeneration->rootSignature || !m_layoutGeneration->rootSignature->IsValid()) {
		throw std::runtime_error("Graphics root signature / pipeline layout is not initialized");
	}
    return m_layoutGeneration->rootSignature.Get();
}

const rhi::PipelineLayout& PSOManager::GetComputeRootSignature() {
	if (!m_layoutGeneration->computeRootSignature || !m_layoutGeneration->computeRootSignature->IsValid()) {
		throw std::runtime_error("Compute root signature / pipeline layout is not initialized");
	}
	return m_layoutGeneration->computeRootSignature.Get();
}

const rhi::PipelineLayout& PSOManager::GetRootSignature(org::BackendInstanceId backendInstance) {
	if (backendInstance == org::BackendInstanceId::Primary) return GetRootSignature();
	if (!m_layoutGeneration->peerRootSignature || !m_layoutGeneration->peerRootSignature->IsValid()) {
		throw std::runtime_error("Peer graphics pipeline layout is not initialized");
	}
	return m_layoutGeneration->peerRootSignature.Get();
}

const rhi::PipelineLayout& PSOManager::GetComputeRootSignature(org::BackendInstanceId backendInstance) {
	if (backendInstance == org::BackendInstanceId::Primary) return GetComputeRootSignature();
	if (!m_layoutGeneration->peerComputeRootSignature || !m_layoutGeneration->peerComputeRootSignature->IsValid()) {
		throw std::runtime_error("Peer compute pipeline layout is not initialized");
	}
	return m_layoutGeneration->peerComputeRootSignature.Get();
}

namespace {
struct LibraryPipeline {
    std::string id;
    br::PipelineLibraryEntryPtr entry;
};

// The library's live pipelines under stable ids: the pipeline's name, and its content key when several share the name.
std::vector<LibraryPipeline> ListLibraryPipelines() {
    std::vector<LibraryPipeline> result;
    auto* library = PSOManager::GetInstance().GetPipelineLibrary();
    if (!library) return result;
    std::map<std::string, uint32_t> nameCounts;
    auto entries = library->LiveEntries();
    for (const auto& entry : entries) ++nameCounts[entry->Name()];
    result.reserve(entries.size());
    for (auto& entry : entries) {
        auto id = entry->Name();
        if (nameCounts[id] > 1) id += std::format("#{:016x}", entry->Key());
        result.push_back({std::move(id), std::move(entry)});
    }
    return result;
}

std::optional<LibraryPipeline> FindLibraryPipeline(const std::string& id) {
    for (auto& pipeline : ListLibraryPipelines()) if (pipeline.id == id) return std::move(pipeline);
    return std::nullopt;
}

std::vector<std::string> LibraryPipelineShaderPaths(const br::PipelineDesc& desc) {
    std::vector<std::string> paths;
    std::visit([&](const auto& value) {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<T, br::ComputePipelineDesc>) {
            paths.push_back(ws2s(value.shader.path));
        } else {
            for (const auto* shader : {&value.vertex, &value.amplification, &value.mesh, &value.pixel})
                if (*shader) paths.push_back(ws2s((*shader)->path));
        }
    }, desc);
    return paths;
}
}

bool PSOManager::RebuildAllPipelines(std::string& error) {
    struct RebuildTarget {
        std::string id;
        ComputeRecipe computeRecipe;
        std::function<br::PipelineState()> rebuild;
        bool isComputeRecipe = false;
    };

    error.clear();
    // Every rebuild below validates against the files as they are now; unchanged shaders still come from the store.
    br::shaderstore::BeginGeneration();
    std::vector<RebuildTarget> targets;
    {
        std::scoped_lock lock(m_cacheMutex, m_livePipelineMutex);
        const auto busy = std::ranges::find_if(m_livePipelines, [](const auto& item) {
            return item.second.compiling;
        });
        if (busy != m_livePipelines.end()) {
            error = "pipeline '" + busy->first + "' is already compiling";
            return false;
        }

        // Invalidate cache-fill jobs which have not published a PipelineState yet.
        // Existing cache entries stay intact because their replaceable slots are
        // rebuilt through m_livePipelines below.
        m_asyncPSOGeneration.fetch_add(1, std::memory_order_acq_rel);
        m_pendingRayTracingPSOs.clear();
        m_pendingOnDemandComputePSOs.clear();
        {
            std::scoped_lock collectionLock(m_rayTracingCollectionMutex);
            ++m_rayTracingCollectionReload;
        }

        targets.reserve(m_livePipelines.size());
        for (auto& [id, entry] : m_livePipelines) {
            entry.compiling = true;
            targets.push_back(RebuildTarget{
                .id = id,
                .computeRecipe = entry.computeRecipe,
                .rebuild = entry.rebuild,
                .isComputeRecipe = entry.supportsDefineOverrides
            });
        }
    }

    std::vector<std::pair<std::string, std::shared_ptr<org::PipelineStatePayload>>> candidates;
    candidates.reserve(targets.size());
    try {
        for (const RebuildTarget& target : targets) {
            br::PipelineState candidate = target.isComputeRecipe
                ? BuildComputePipeline(target.computeRecipe)
                : target.rebuild();
            auto payload = candidate.GetPayload();
            if (!payload) {
                throw std::runtime_error("pipeline '" + target.id + "' produced no payload");
            }
            candidates.emplace_back(target.id, std::move(payload));
        }
    } catch (const std::exception& exception) {
        error = exception.what();
    } catch (...) {
        error = "unknown shader compilation failure";
    }

    // The library's pipelines, on every device they were built for. The caller stalled the GPU and rebuilds the graph after.
    br::PipelineLibrary* library = GetPipelineLibrary();
    std::vector<std::pair<br::PipelineLibraryEntryPtr, uint64_t>> libraryRebuilds;
    // A reload publishes everything or nothing: what it built for the library must not publish after another pipeline failed,
    // since no new graph would declare the changed interfaces.
    const auto discardLibraryRebuilds = [&] {
        for (const auto& [entry, generation] : libraryRebuilds) library->DiscardRebuilt(entry, generation);
    };
    if (error.empty() && library) {
        auto pipelines = ListLibraryPipelines();
        auto remaining = std::make_shared<std::atomic<size_t>>(pipelines.size());
        auto failureMutex = std::make_shared<std::mutex>();
        auto failure = std::make_shared<std::string>();
        for (const auto& pipeline : pipelines) {
            br::PipelineRebuildOptions rebuild;
            rebuild.bypassCache = false;
            rebuild.allowInterfaceChange = true;
            rebuild.completed = [remaining, failureMutex, failure, id = pipeline.id](const std::string& buildError) {
                if (!buildError.empty()) {
                    std::scoped_lock failureLock(*failureMutex);
                    if (failure->empty()) *failure = "pipeline '" + id + "': " + buildError;
                }
                if (remaining->fetch_sub(1, std::memory_order_acq_rel) == 1) remaining->notify_all();
            };
            const auto generation = library->Rebuild(pipeline.entry, std::move(rebuild));
            libraryRebuilds.emplace_back(pipeline.entry, generation);
        }
        for (auto left = remaining->load(); left; left = remaining->load()) remaining->wait(left);
        std::scoped_lock failureLock(*failureMutex);
        error = *failure;
    }

    std::scoped_lock lock(m_livePipelineMutex);
    if (!error.empty()) {
        discardLibraryRebuilds();
        for (const RebuildTarget& target : targets) {
            if (auto entry = m_livePipelines.find(target.id); entry != m_livePipelines.end()) {
                entry->second.compiling = false;
            }
        }
        return false;
    }

    for (auto& [id, payload] : candidates) {
        auto entryIt = m_livePipelines.find(id);
        if (entryIt == m_livePipelines.end()) {
            error = "pipeline '" + id + "' was removed during global rebuild";
            break;
        }
        LivePipelineEntry& entry = entryIt->second;
        uint64_t nextGeneration = 1;
        for (const auto& generation : entry.generations) {
            nextGeneration = std::max(nextGeneration, generation->generation + 1);
        }
        payload->generation = nextGeneration;
        payload->label = "global-rebuild-" + std::to_string(nextGeneration);
    }
    if (!error.empty()) {
        discardLibraryRebuilds();
        for (const RebuildTarget& target : targets) {
            if (auto entry = m_livePipelines.find(target.id); entry != m_livePipelines.end()) {
                entry->second.compiling = false;
            }
        }
        return false;
    }

    for (auto& [id, payload] : candidates) {
        LivePipelineEntry& entry = m_livePipelines.at(id);
        entry.state.ReplacePayload(payload);
        entry.generations.push_back(payload);
        entry.generationDefineOverrides[payload->generation] = {};
        while (entry.generations.size() > 8) {
            const auto activePayload = entry.state.GetPayload();
            const auto evictionIt = std::ranges::find_if(
                entry.generations,
                [&activePayload](const auto& generation) {
                    return generation != activePayload;
                });
            if (evictionIt == entry.generations.end()) {
                break;
            }
            entry.generationDefineOverrides.erase((*evictionIt)->generation);
            entry.generations.erase(evictionIt);
        }
        entry.compiling = false;
    }
    if (library) library->PublishRebuilt();
    {
        // Every ray tracing pipeline was built again above: a collection none of them linked has bytecode of replaced shaders.
        std::scoped_lock collectionLock(m_rayTracingCollectionMutex);
        std::erase_if(m_rayTracingCollections, [this](const auto& item) {
            return item.second.lastUsedReload != m_rayTracingCollectionReload;
        });
    }
    m_pipelineEpoch.fetch_add(1, std::memory_order_acq_rel);
    spdlog::info("PSOManager: globally rebuilt {} registered and {} described pipelines", candidates.size(), libraryRebuilds.size());
    return true;
}

std::vector<br::diagnostics::LivePipelineInfo> PSOManager::ListPipelines() const
{
    std::scoped_lock lock(m_livePipelineMutex);
    std::vector<br::diagnostics::LivePipelineInfo> result;
    result.reserve(m_livePipelines.size());
    for (const auto& pipeline : ListLibraryPipelines()) {
        const auto payload = pipeline.entry->State().GetPayload();
        br::diagnostics::LivePipelineInfo info;
        info.id = pipeline.id;
        info.displayName = pipeline.entry->Name();
        info.kind = std::holds_alternative<br::ComputePipelineDesc>(pipeline.entry->Desc())
            ? br::extensions::PipelineKind::Compute : br::extensions::PipelineKind::Graphics;
        info.shaderPaths = LibraryPipelineShaderPaths(pipeline.entry->Desc());
        info.activeGeneration = payload ? payload->generation : 0;
        info.sourceHash = payload ? payload->sourceHash : 0;
        info.bytecodeHash = payload ? payload->bytecodeHash : 0;
        info.label = payload ? payload->label : std::string{};
        if (payload) {
            if (const auto ids = m_libraryJobs.defineOverrides.find(pipeline.id); ids != m_libraryJobs.defineOverrides.end())
                if (const auto generation = ids->second.find(payload->generation); generation != ids->second.end())
                    info.defineOverrides = generation->second;
        }
        info.compiling = m_libraryJobs.compiling.contains(pipeline.id);
        result.push_back(std::move(info));
    }
    for (const auto& [_, entry] : m_livePipelines) {
        const auto payload = entry.state.GetPayload();
        br::diagnostics::LivePipelineInfo info;
        info.id = entry.id;
        info.displayName = entry.displayName;
        info.kind = entry.kind;
        info.shaderPaths = entry.shaderPaths;
        info.activeGeneration = payload ? payload->generation : 0;
        info.sourceHash = payload ? payload->sourceHash : 0;
        info.bytecodeHash = payload ? payload->bytecodeHash : 0;
        info.label = payload ? payload->label : std::string{};
        if (payload) {
            if (const auto definesIt = entry.generationDefineOverrides.find(payload->generation);
                definesIt != entry.generationDefineOverrides.end()) {
                info.defineOverrides = definesIt->second;
            }
        }
        info.compiling = entry.compiling;
        result.push_back(std::move(info));
    }
    std::ranges::sort(result, {}, &br::diagnostics::LivePipelineInfo::id);
    return result;
}

std::optional<br::diagnostics::LiveJobInfo> PSOManager::GetLiveJob(uint64_t jobId) const
{
    std::scoped_lock lock(m_livePipelineMutex);
    const auto it = m_liveJobs.find(jobId);
    return it == m_liveJobs.end() ? std::nullopt : std::optional<br::diagnostics::LiveJobInfo>{ it->second };
}

uint64_t PSOManager::RequestRecompile(const std::string& pipelineId, br::diagnostics::RecompileOptions options)
{
    ComputeRecipe recipe;
    std::function<br::PipelineState()> rebuild;
    bool supportsDefineOverrides = false;
    const uint64_t jobId = m_nextLiveJobId.fetch_add(1, std::memory_order_relaxed);
    {
        std::scoped_lock lock(m_livePipelineMutex);
        auto entryIt = m_livePipelines.find(pipelineId);
        if (entryIt == m_livePipelines.end()) {
            auto library = FindLibraryPipeline(pipelineId);
            if (!library) throw std::runtime_error("Unknown live pipeline '" + pipelineId + "'");
            if (!m_libraryJobs.compiling.insert(pipelineId).second)
                throw std::runtime_error("Pipeline '" + pipelineId + "' already has a live compile in progress");
            m_liveJobs.emplace(jobId, br::diagnostics::LiveJobInfo{
                .id = jobId,
                .pipelineId = pipelineId,
                .state = br::diagnostics::LiveJobState::Compiling
            });
            br::PipelineRebuildOptions rebuild;
            rebuild.label = options.label;
            std::map<std::string, std::string> defineOverrides;
            for (const auto& [name, value] : options.defineOverrides) {
                rebuild.defineOverrides.push_back({name, value});
                defineOverrides.emplace(ws2s(name), ws2s(value));
            }
            rebuild.completed = [this, jobId, pipelineId](const std::string& error) {
                // Rebuild can complete inline, under this function's lock, when the task service refuses the build.
                TaskSchedulerManager::GetInstance().Submit(TaskLane::Background, TaskDomain::ShaderCompile, "PSOManager::LiveRecompileDone",
                    [this, jobId, pipelineId, error] {
                        std::scoped_lock lock(m_livePipelineMutex);
                        const auto jobIt = m_liveJobs.find(jobId);
                        if (jobIt == m_liveJobs.end()) return; // Cleanup dropped the job.
                        m_libraryJobs.compiling.erase(pipelineId);
                        auto& job = jobIt->second;
                        if (error.empty()) {
                            job.state = br::diagnostics::LiveJobState::ReadyToPublish;
                            m_libraryJobs.awaitingPublish.push_back(jobId);
                        } else {
                            job.state = br::diagnostics::LiveJobState::Failed;
                            job.error = error;
                        }
                    });
            };
            const auto generation = GetPipelineLibrary()->Rebuild(library->entry, std::move(rebuild));
            m_liveJobs.at(jobId).generation = generation;
            m_libraryJobs.defineOverrides[pipelineId][generation] = std::move(defineOverrides);
            return jobId;
        }
        if (entryIt->second.compiling) {
            throw std::runtime_error("Pipeline '" + pipelineId + "' already has a live compile in progress");
        }
        entryIt->second.compiling = true;
        recipe = entryIt->second.computeRecipe;
        rebuild = entryIt->second.rebuild;
        supportsDefineOverrides = entryIt->second.supportsDefineOverrides;
        if (!options.defineOverrides.empty() && entryIt->second.rebuildWithDefines) {
            // Ray tracing: rebuild the recipe with the overrides applied.
            rebuild = [rebuildWithDefines = entryIt->second.rebuildWithDefines, overrides = options.defineOverrides]() { return rebuildWithDefines(overrides); };
        } else if (!supportsDefineOverrides && !options.defineOverrides.empty()) {
            entryIt->second.compiling = false;
            throw std::runtime_error("Define overrides are only supported for directly registered compute pipelines");
        }
        m_liveJobs.emplace(jobId, br::diagnostics::LiveJobInfo{
            .id = jobId,
            .pipelineId = pipelineId,
            .state = br::diagnostics::LiveJobState::Queued
        });
    }

    TaskSchedulerManager::GetInstance().Submit(
        TaskLane::Background,
        TaskDomain::ShaderCompile,
        "PSOManager::LiveRecompile::" + pipelineId,
        [this,
            pipelineId,
            jobId,
            recipe = std::move(recipe),
            rebuild = std::move(rebuild),
            supportsDefineOverrides,
            options = std::move(options)]() mutable {
            {
                std::scoped_lock lock(m_livePipelineMutex);
                if (auto it = m_liveJobs.find(jobId); it != m_liveJobs.end()) {
                    it->second.state = br::diagnostics::LiveJobState::Compiling;
                }
            }
            try {
                // The candidate reads the source files again. What it builds is stored under what it read, so an
                // edited candidate can never stand in for the unedited shader on a later launch.
                ScopedShaderReload reload;
                br::PipelineState candidate = supportsDefineOverrides
                    ? BuildComputePipeline(recipe, &options)
                    : rebuild();
                auto payload = candidate.GetPayload();
                if (!options.label.empty()) {
                    payload->label = options.label;
                }
                std::scoped_lock lock(m_livePipelineMutex);
                auto entryIt = m_livePipelines.find(pipelineId);
                if (entryIt == m_livePipelines.end()) {
                    throw std::runtime_error("Pipeline was removed while recompiling");
                }
                uint64_t nextGeneration = 1;
                for (const auto& generation : entryIt->second.generations) {
                    nextGeneration = std::max(nextGeneration, generation->generation + 1);
                }
                payload->generation = nextGeneration;
                payload->label = options.label.empty()
                    ? "generation-" + std::to_string(nextGeneration)
                    : options.label;
                std::map<std::string, std::string> defineOverrides;
                for (const auto& [name, value] : options.defineOverrides) {
                    defineOverrides.emplace(ws2s(name), ws2s(value));
                }
                m_pendingLivePublications.push_back(
                    { jobId, pipelineId, std::move(payload), std::move(defineOverrides) });
                auto& job = m_liveJobs.at(jobId);
                job.state = br::diagnostics::LiveJobState::ReadyToPublish;
                job.generation = nextGeneration;
            } catch (const std::exception& exception) {
                std::scoped_lock lock(m_livePipelineMutex);
                if (auto entryIt = m_livePipelines.find(pipelineId); entryIt != m_livePipelines.end()) {
                    entryIt->second.compiling = false;
                }
                auto& job = m_liveJobs.at(jobId);
                job.state = br::diagnostics::LiveJobState::Failed;
                job.error = exception.what();
            } catch (...) {
                std::scoped_lock lock(m_livePipelineMutex);
                if (auto entryIt = m_livePipelines.find(pipelineId); entryIt != m_livePipelines.end()) {
                    entryIt->second.compiling = false;
                }
                auto& job = m_liveJobs.at(jobId);
                job.state = br::diagnostics::LiveJobState::Failed;
                job.error = "Unknown shader compilation failure";
            }
        });
    return jobId;
}

uint64_t PSOManager::RequestActivation(const std::string& pipelineId, uint64_t generation)
{
    const uint64_t jobId = m_nextLiveJobId.fetch_add(1, std::memory_order_relaxed);
    std::scoped_lock lock(m_livePipelineMutex);
    const auto entryIt = m_livePipelines.find(pipelineId);
    if (entryIt == m_livePipelines.end()) {
        auto library = FindLibraryPipeline(pipelineId);
        if (!library) throw std::runtime_error("Unknown live pipeline '" + pipelineId + "'");
        if (m_libraryJobs.compiling.contains(pipelineId))
            throw std::runtime_error("Pipeline '" + pipelineId + "' has a live compile in progress");
        if (!GetPipelineLibrary()->Activate(library->entry, generation))
            throw std::runtime_error("Pipeline '" + pipelineId + "' has no retained generation " + std::to_string(generation));
        m_liveJobs.emplace(jobId, br::diagnostics::LiveJobInfo{
            .id = jobId,
            .pipelineId = pipelineId,
            .state = br::diagnostics::LiveJobState::ReadyToPublish,
            .generation = generation
        });
        m_libraryJobs.awaitingPublish.push_back(jobId);
        return jobId;
    }
    if (entryIt->second.compiling) {
        throw std::runtime_error("Pipeline '" + pipelineId + "' has a live compile in progress");
    }
    const bool found = std::ranges::any_of(entryIt->second.generations, [generation](const auto& payload) {
        return payload->generation == generation;
    });
    if (!found) {
        throw std::runtime_error(
            "Pipeline '" + pipelineId + "' has no retained generation " + std::to_string(generation));
    }
    m_liveJobs.emplace(jobId, br::diagnostics::LiveJobInfo{
        .id = jobId,
        .pipelineId = pipelineId,
        .state = br::diagnostics::LiveJobState::ReadyToPublish,
        .generation = generation
    });
    m_pendingLiveActivations.push_back({ jobId, pipelineId, generation });
    return jobId;
}

namespace {
bool PipelineResourcesMatch(const org::PipelineResources& left, const org::PipelineResources& right)
{
    return left.mandatoryResourceDescriptorSlots == right.mandatoryResourceDescriptorSlots &&
        left.optionalResourceDescriptorSlots == right.optionalResourceDescriptorSlots;
}
}

void PSOManager::PublishPendingLivePipelines()
{
    std::scoped_lock lock(m_livePipelineMutex);
    // The library published a job's result before reporting it, or does so here.
    if (auto* library = GetPipelineLibrary()) library->PublishRebuilt();
    for (const auto jobId : m_libraryJobs.awaitingPublish) {
        auto& job = m_liveJobs.at(jobId);
        // A newer rebuild (a shader reload) keeps a finished one from being published: its generation is then not retained.
        const auto pipeline = FindLibraryPipeline(job.pipelineId);
        if (pipeline && pipeline->entry->Status(org::DeviceInstanceId::Primary) != br::PipelineBuildStatus::Idle &&
            !std::ranges::contains(GetPipelineLibrary()->RetainedGenerations(pipeline->entry), job.generation)) {
            job.state = br::diagnostics::LiveJobState::Failed;
            job.error = "superseded by a newer rebuild before it was published";
            continue;
        }
        job.state = br::diagnostics::LiveJobState::Published;
        m_pipelineEpoch.fetch_add(1, std::memory_order_acq_rel);
        spdlog::info("PSOManager: published live pipeline '{}' generation={}", job.pipelineId, job.generation);
    }
    m_libraryJobs.awaitingPublish.clear();
    while (!m_pendingLivePublications.empty()) {
        PendingPublication publication = std::move(m_pendingLivePublications.front());
        m_pendingLivePublications.pop_front();
        auto entryIt = m_livePipelines.find(publication.pipelineId);
        if (entryIt == m_livePipelines.end()) {
            continue;
        }
        LivePipelineEntry& entry = entryIt->second;
        const auto active = entry.state.GetPayload();
        auto& job = m_liveJobs.at(publication.jobId);
        if (!active ||
            active->resourceIDsHash != publication.payload->resourceIDsHash ||
            !PipelineResourcesMatch(active->pipelineResources, publication.payload->pipelineResources)) {
            entry.compiling = false;
            job.state = br::diagnostics::LiveJobState::Failed;
            job.error = "Shader resource interface changed; use structural shader reload";
            continue;
        }

        org::DescriptorHeapManager::GetInstance().RetireExecutionLease(entry.state.ReplacePayload(publication.payload));
        entry.generations.push_back(publication.payload);
        entry.generationDefineOverrides[publication.payload->generation] =
            std::move(publication.defineOverrides);
        while (entry.generations.size() > 8) {
            const auto activePayload = entry.state.GetPayload();
            const auto evictionIt = std::ranges::find_if(
                entry.generations,
                [&activePayload](const auto& generation) {
                    return generation != activePayload;
                });
            if (evictionIt == entry.generations.end()) {
                break;
            }
            entry.generationDefineOverrides.erase((*evictionIt)->generation);
            entry.generations.erase(evictionIt);
        }
        entry.compiling = false;
        job.state = br::diagnostics::LiveJobState::Published;
        m_pipelineEpoch.fetch_add(1, std::memory_order_acq_rel);
        spdlog::info(
            "PSOManager: published live pipeline '{}' generation={} label='{}'",
            publication.pipelineId,
            publication.payload->generation,
            publication.payload->label);
    }

    while (!m_pendingLiveActivations.empty()) {
        PendingActivation activation = std::move(m_pendingLiveActivations.front());
        m_pendingLiveActivations.pop_front();
        auto entryIt = m_livePipelines.find(activation.pipelineId);
        if (entryIt == m_livePipelines.end()) {
            continue;
        }
        auto generationIt = std::ranges::find_if(
            entryIt->second.generations,
            [generation = activation.generation](const auto& payload) {
                return payload->generation == generation;
            });
        auto& job = m_liveJobs.at(activation.jobId);
        if (generationIt == entryIt->second.generations.end()) {
            job.state = br::diagnostics::LiveJobState::Failed;
            job.error = "Requested generation is no longer retained";
            continue;
        }
        auto retired = entryIt->second.state.ReplacePayload(*generationIt);
        if (retired != *generationIt) {
            org::DescriptorHeapManager::GetInstance().RetireExecutionLease(std::move(retired));
        }
        job.state = br::diagnostics::LiveJobState::Published;
        m_pipelineEpoch.fetch_add(1, std::memory_order_acq_rel);
        spdlog::info(
            "PSOManager: activated live pipeline '{}' generation={}",
            activation.pipelineId,
            activation.generation);
    }
}

uint64_t PSOManager::GetPipelineEpoch() const
{
    return m_pipelineEpoch.load(std::memory_order_acquire);
}

br::diagnostics::PipelineGenerationSnapshot PSOManager::GetPipelineGenerationSnapshot() const
{
    br::diagnostics::PipelineGenerationSnapshot snapshot;
    snapshot.epoch = GetPipelineEpoch();
    snapshot.pipelines = ListPipelines();
    uint64_t digest = 14695981039346656037ull;
    for (const br::diagnostics::LivePipelineInfo& pipeline : snapshot.pipelines) {
        util::hash_combine_u64(digest, HashStringStable(pipeline.id));
        util::hash_combine_u64(digest, pipeline.activeGeneration);
        util::hash_combine_u64(digest, pipeline.bytecodeHash);
    }
    snapshot.digest = digest;
    return snapshot;
}

