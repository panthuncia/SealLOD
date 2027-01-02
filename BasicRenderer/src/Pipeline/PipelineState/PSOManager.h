#pragma once

#include <chrono>
#include <directx/d3d12.h>
#include <wrl.h>
#include <unordered_map>
#include <unordered_set>
#include <string>
#include <string_view>
#include <filesystem>
#include <optional>
#include <mutex>
#include <shared_mutex>
#include <atomic>
#include <deque>
#include <functional>
#include <map>
#include <set>
#include <memory>
#include <boost/container_hash/hash.hpp>

#include <rhi.h>
#include <BasicRenderer/Pipeline/PipelineDesc.h>
#include "Render/QueueKind.h"
#include <BasicRenderer/Pipeline/PipelineDesc.h>

#pragma warning(push, 0)   // Disable all warnings for dxc header
#include "ThirdParty/DirectX/dxcapi.h"
#pragma warning(pop)
#include "BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h"
#include <BasicRenderer/Pipeline/PSOFlags.h>
#include "BasicRenderer/Assets/TechniqueDescriptor.h"
#include <BasicRenderer/Streaming/TaskScheduler.h>

using Microsoft::WRL::ComPtr;



#include <BasicRenderer/Extensions/ShaderCompilationTypes.h>
#include <BasicRenderer/Diagnostics/PipelineControl.h>

// A DXR state object made from one library, and any further libraries on its descriptor slots, with the compute root signature
// as its global layout. D3D12 only.
struct RayTracingPipelineRecipe {
    struct Shader {
        rhi::ShaderStage stage{};
        std::string exportName;
    };
    struct HitGroup {
        std::string name;
        std::string closestHit;
        std::string anyHit;
    };
    std::wstring libraryPath;
    std::wstring target = L"lib_6_10";
    std::vector<std::pair<std::wstring, std::wstring>> defines;
    // Each ray generation and miss shader becomes a group of its own, named after its export.
    std::vector<Shader> shaders;
    std::vector<HitGroup> hitGroups;
    // Further libraries in the state object (a material program's closest hit: Lighting/PathTracing/PathTracePrograms.h). Each
    // is compiled with the main library's descriptor slots (ShaderLibraryInfo::fixedSlots), its shaders as the pruner's roots, so
    // every library reads the same root constants. Its shaders' exports must be unique in the state object.
    struct Library {
        std::wstring path;
        std::vector<std::pair<std::wstring, std::wstring>> defines;
        std::vector<Shader> shaders;
    };
    std::vector<Library> libraries;
    uint32_t maxPayloadBytes = 0;
    uint32_t maxAttributeBytes = 8;
    uint32_t maxRecursionDepth = 1;
    rhi::RayTracingPipelineFlags flags = static_cast<rhi::RayTracingPipelineFlags>(
        rhi::RTPipeline_AllowClusteredGeometry | rhi::RTPipeline_SkipProceduralPrimitives);
    std::string debugName;

    // Every group, in the order the state object numbers them. RtShaderTable finds shader identifiers through this.
    std::vector<std::string> GroupNames() const;
};

namespace org::services { class ShaderIncludeTracker; }
namespace br { class PipelineLibrary; }
class PSOManagerShaderBuild;

class PSOManager {
public:


    static PSOManager& GetInstance();

    void initialize();
    void initializeShaderCompiler();
    void Cleanup();




    // shadowingMode is the ShadowingMode the variant is compiled for; the pass passes the mode it sets in the root constants.
    // variant: 0 one grid dispatch; 1 the complex tile list; 2 the simple tile list; 3 the small pixel list; 4 the grid, simple
    // class; 5 the general pixel list; 6 the general4 pixel list; 7 the single pixel list (one closure with extensions, D133);
    // 8 the small extended pixel list (two closures with extensions, D176); 9 and 10 the general and general4
    // extended pixel lists; 11 the plain single pixel list (one closure without extensions) (SlabTileClassificationPasses.h; lighting classes of storage layout 7);
    // 12 the sun's shadow of the simple class's pixels, which variant 4 then reads: with virtual shadow maps only.
    // As a description for the pipeline library: DeferredShadingPass declares its graph's variants, and the preprocess compiles
    // every switchable one (br::assets::PrecompileRecordedShaderArtifacts; docs/material/Materials_Cutover.md stage 5b).
    static constexpr uint32_t kDeferredVariantCount = 13;
    static constexpr uint32_t kDeferredSunShadowVariant = 12;
    // Whether a graph of this shadowing mode can run the variant.
    static bool HasDeferredVariant(uint32_t shadowingMode, uint32_t variant);
    br::ComputePipelineDesc DeferredPipelineDesc(UINT psoFlags, uint32_t shadowingMode, uint32_t variant);
    // Pipeline cache entries live until Cleanup(); passes may cache references
    // to them keyed on this generation.
    uint64_t PipelineCacheGeneration() const noexcept { return m_asyncPSOGeneration.load(std::memory_order_acquire); }
    // On-demand variants (TryGetOrRequestPipelineState) requested and not yet compiled, queued ones included.
    uint32_t PendingAsyncPipelineCount() const noexcept { return m_asyncPSOsPending.load(std::memory_order_acquire); }
    // Resolves through the shader store every D3D12 bundle runs have recorded (the compile manifest beside the store),
    // dropping those that no longer compile. For an offline tool after the shader sources change. progress gets (done, total).
    struct RecordedShaderReplay {
        std::size_t resolved = 0;
        // Lines not compiled because a generated include they name (a define whose value is a quoted path under a registered
        // prefix, such as a material program's file) is not in this process's folder: not a compile failure. Kept in the manifest
        // until PruneRetiredRecordedShaderBundles, for the recompiles that read them (a new dispatch, a renamed program).
        std::size_t sourceMissing = 0;
        std::size_t failed = 0; // lines dropped because they no longer compile
        // Lines skipped, not compiled, because a generated include they name is one this build no longer makes
        // (br::RegisterRetiredSourceCheck): kept in the manifest until PruneRetiredRecordedShaderBundles.
        std::size_t retired = 0;
        // Lines skipped, not compiled, because no launch is known to ask for a generated include they name
        // (br::RegisterUnwantedSourceCheck): kept, and compiled by CompileSkippedRecordedShaderBundles if one turns out to.
        std::size_t unwanted = 0;
    };
    RecordedShaderReplay PrecompileRecordedShaderBundles(const std::function<void(std::size_t, std::size_t)>& progress = {});
    // Compiles the lines the last replay skipped as unwanted whose generated includes are wanted now: for an offline compile that
    // has identified its content's programs since (also while the replay still runs). Returns the lines compiled.
    std::size_t CompileSkippedRecordedShaderBundles();
    // Drops from the compile manifest the lines the replay skips as retired or missing (above), and those that name `deletedIncludes`
    // (generated files about to be deleted: ProgramSourceStore::PlanPrune), once nothing reads them: the offline compile's last
    // step, after its renames of known programs read their old lines. Returns the lines dropped.
    std::size_t PruneRetiredRecordedShaderBundles(const std::vector<std::string>& deletedIncludes = {});
    // Creates and drops the recorded compute pipelines whose stored bytecode is at least `minimumBytecode` bytes, largest first, on
    // `threads` threads, so the driver's disk cache holds them. Reads bytecode from the shader store only: compiles no shader.
    // Starts no pipeline after `budget`. Needs the primary device (D3D12) and the root signatures.
    struct RecordedPipelineBuild {
        std::size_t created = 0;
        std::size_t failed = 0;    // the device refused them (a feature it lacks, or a pass's own root signature)
        std::size_t notStored = 0; // recorded, but the store has no current bytecode
        std::size_t left = 0;      // not started within the budget
    };
    RecordedPipelineBuild BuildRecordedComputePipelines(std::size_t minimumBytecode, std::size_t threads, std::chrono::seconds budget);
    // Compiles again, with `value`, every recorded bundle that has the define `name`: a generated include the host replaces
    // as content changes (the program table's displacement dispatch, MATERIALS_DISPLACEMENT_DISPATCH), so the runtime that
    // starts with the new value finds its pipelines compiled. Returns the bundles compiled; failures are logged, not dropped.
    std::size_t PrecompileRecordedShaderBundlesWithDefine(const std::wstring& name, const std::wstring& value);
    // Compiles again every recorded bundle that has one of `renames`' (name, old value) defines, each such define given its new
    // value: a generated include renamed since the bundle was recorded (a material program's file and namespace after a
    // generator change, recorded by a contributor's pass). Returns the bundles compiled.
    std::size_t PrecompileRecordedShaderBundlesRenamingDefines(const std::map<std::pair<std::wstring, std::wstring>, std::wstring>& renames);
    // Compiles again, with `defines` ahead of their own, every recorded compute bundle `select` takes that has none of them: a
    // variant every pipeline of a family adds first (the ray hit defines, CLodRtHitDefines: the program table's coverage
    // dispatch, OP6.3c), so a runtime that starts with it finds those pipelines compiled although no run recorded them (their
    // generated include keeps them out of the manifest). Returns the bundles compiled; failures are logged.
    std::size_t PrecompileRecordedShaderBundlesWithLeadingDefines(const std::vector<std::pair<std::wstring, std::wstring>>& defines,
        const std::function<bool(const ShaderInfo& compute)>& select);
    // The same with `defines` after their own: a variant a pass declares by appending defines (the terrain RVT's host bake,
    // TERRAIN_RVT_HOST_BAKE and the land form's program). `alreadyRecorded`, when given, counts the
    // bundles made that the manifest already holds as they are (a run recorded the same variant), which checks the order.
    std::size_t PrecompileRecordedShaderBundlesWithTrailingDefines(const std::vector<std::pair<std::wstring, std::wstring>>& defines,
        const std::function<bool(const ShaderInfo& compute)>& select, std::size_t* alreadyRecorded = nullptr);

    // Compiles and creates the state object on the calling thread, unless the same recipe was made before. Throws when the
    // primary backend isn't D3D12. It has no peer-backend build: ResolvePipeline leaves it absent, so its pass must stay on
    // the primary device.
    br::PipelineState MakeRayTracingPipeline(RayTracingPipelineRecipe recipe);
    // The same, on a shader-compile worker: returns null until the state object exists. Creating one can stall for long
    // enough that a frame must not wait on it.
    const br::PipelineState* TryGetRayTracingPipeline(const RayTracingPipelineRecipe& recipe);
    // A compute pipeline on the compute root signature, compiled on a shader-compile worker on first request: null until it
    // exists. For a pass whose defines follow runtime state (the lens self-test's generated polynomial include).
    const br::PipelineState* TryGetComputePipeline(const std::wstring& shaderPath, const std::wstring& entryPoint,
        const std::vector<std::pair<std::wstring, std::wstring>>& defines, const std::string& debugName);

    // The library that builds the pipelines passes declare by description (br::render::DeclarePipeline). The renderer
    // creates it with the task service and the device, before any graph is built.
    void SetPipelineLibrary(std::shared_ptr<br::PipelineLibrary> library) { m_pipelineLibrary = std::move(library); }
    br::PipelineLibrary* GetPipelineLibrary() const noexcept { return m_pipelineLibrary.get(); }
    std::shared_ptr<const void> CaptureLayoutOwner(rhi::PipelineLayoutHandle layout) const;
    const rhi::PipelineLayout& GetRootSignature();
    const rhi::PipelineLayout& GetComputeRootSignature();
	const rhi::PipelineLayout& GetRootSignature(org::BackendInstanceId backendInstance);
	const rhi::PipelineLayout& GetComputeRootSignature(org::BackendInstanceId backendInstance);
    bool RebuildAllPipelines(std::string& error);
    std::vector<br::diagnostics::LivePipelineInfo> ListPipelines() const;
    std::optional<br::diagnostics::LiveJobInfo> GetLiveJob(uint64_t jobId) const;
    uint64_t RequestRecompile(const std::string& pipelineId, br::diagnostics::RecompileOptions options = {});
    uint64_t RequestActivation(const std::string& pipelineId, uint64_t generation);
    // Render thread, at a frame's start. A replaced pipeline is freed once the work submitted so far has completed.
    void PublishPendingLivePipelines();
    uint64_t GetPipelineEpoch() const;
    br::diagnostics::PipelineGenerationSnapshot GetPipelineGenerationSnapshot() const;
    std::vector<DxcDefine> GetShaderDefines(UINT psoFlags);
	ShaderBundle CompileShaders(const ShaderInfoBundle& shaderInfoBundle);
	ShaderBundle CompileShaders(const ShaderInfoBundle& shaderInfoBundle, org::BackendInstanceId backendInstance);
	// For org::PipelineLibrary's builds. A reload reads the source files again before asking the shader store.
	ShaderBundle CompileShadersForPipelineLibrary(const ShaderInfoBundle& shaderInfoBundle, org::BackendInstanceId backendInstance, bool bypassCache);
	void PrecompileShaderBundleArtifact(const ShaderInfoBundle& shaderInfoBundle);
	ShaderLibraryBundle CompileShaderLibrary(const ShaderLibraryInfo& libraryInfo, const std::vector<DxcDefine>& defines = {});

    // A device rejected bytecode the shader store returned (ShaderBundle::storeKey*): the artifact is deleted, so the
    // next request builds it from source. False if the bytecode was not from the store.
    static bool DiscardStoredShaders(uint64_t storeKeyHigh, uint64_t storeKeyLow);

private:
    std::size_t PrecompileRecordedShaderBundlesWithAddedDefines(const std::vector<std::pair<std::wstring, std::wstring>>& defines,
        const std::function<bool(const ShaderInfo& compute)>& select, bool leading, std::size_t* alreadyRecorded);
    // The permutation caches' compute pipelines (deferred shading, software raster, ...), primary device only. Passes declare
    // theirs through org::RenderPassBuilder::Pipeline instead.
    br::PipelineState MakeComputePipeline(rhi::PipelineLayoutHandle layout,
        const wchar_t* shaderPath,
        const wchar_t* entryPoint,
        std::vector<DxcDefine> defines = {},
        const char* debugName = nullptr,
        std::shared_ptr<const void> layoutOwner = {},
        const wchar_t* target = L"cs_6_6");
    struct OwnedDefine {
        std::wstring name;
        std::wstring value;
    };

    struct ComputeRecipe {
        rhi::PipelineLayoutHandle layout{};
        std::shared_ptr<const void> layoutOwner;
        std::wstring shaderPath;
        std::wstring entryPoint;
        std::vector<OwnedDefine> defines;
        std::string debugName;
        std::wstring target = L"cs_6_6";
    };

    struct LivePipelineEntry {
        std::string id;
        std::string displayName;
        br::extensions::PipelineKind kind = br::extensions::PipelineKind::Compute;
        br::PipelineState state;
        ComputeRecipe computeRecipe;
        std::function<br::PipelineState()> rebuild;
        // Ray tracing pipelines: the recipe rebuilt with define overrides (added, or replacing a define of the same name).
        std::function<br::PipelineState(const std::map<std::wstring, std::wstring>&)> rebuildWithDefines;
        std::vector<std::string> shaderPaths;
        uint64_t rayTracingRecipeHash = 0;
        bool supportsDefineOverrides = false;
        std::deque<std::shared_ptr<org::PipelineStatePayload>> generations;
        std::map<uint64_t, std::map<std::string, std::string>> generationDefineOverrides;
        bool compiling = false;
    };

    // The pipelines passes declared by description live in org::PipelineLibrary, which also builds and retains them. These
    // are what the live-pipeline surface adds on top of it.
    struct LibraryPipelineJobs {
        std::set<std::string> compiling;
        std::vector<uint64_t> awaitingPublish;
        std::map<std::string, std::map<uint64_t, std::map<std::string, std::string>>> defineOverrides;
    };
    LibraryPipelineJobs m_libraryJobs; // Guarded by m_livePipelineMutex.

    struct PendingPublication {
        uint64_t jobId = 0;
        std::string pipelineId;
        std::shared_ptr<org::PipelineStatePayload> payload;
        std::map<std::string, std::string> defineOverrides;
    };

    struct PendingActivation {
        uint64_t jobId = 0;
        std::string pipelineId;
        uint64_t generation = 0;
    };

    struct ShaderCompileOptions
    {
        std::wstring entryPoint;
        std::wstring target;
        std::vector<DxcDefine> defines;
        bool emitSpirv = false;
        bool enableDebugInfo = false;
        bool warningsAsErrors = true;
    };

    struct SourceData {
        DxcBuffer                  buffer;
        Microsoft::WRL::ComPtr<IDxcBlobEncoding> blob;
    };

    std::shared_ptr<br::PipelineLibrary> m_pipelineLibrary;
    PSOManager() = default;
    struct LayoutGeneration {
        rhi::PipelineLayoutPtr rootSignature, peerRootSignature;
        rhi::PipelineLayoutPtr computeRootSignature, peerComputeRootSignature;
        rhi::PipelineLayoutPtr debugRootSignature, environmentConversionRootSignature;
    };
    std::shared_ptr<LayoutGeneration> m_layoutGeneration = std::make_shared<LayoutGeneration>();

    std::unordered_map<uint64_t, br::PipelineState> m_rayTracingPSOCache;
    std::unordered_map<uint64_t, br::PipelineState> m_onDemandComputePSOCache;

    std::unordered_set<uint64_t> m_pendingRayTracingPSOs;
    // Ray tracing collections of material programs' closest hits, by bytecode and pipeline configuration: a state object with
    // more hit groups links them instead of compiling every closest hit again (Materials_Cutover.md stage 14b).
    std::mutex m_rayTracingCollectionMutex;
    struct RayTracingCollection {
        std::shared_ptr<rhi::PipelinePtr> pipeline;
        uint64_t lastUsedReload = 0; // m_rayTracingCollectionReload when a pipeline last linked it.
    };
    std::unordered_map<uint64_t, RayTracingCollection> m_rayTracingCollections;
    uint64_t m_rayTracingCollectionReload = 0; // Counts RebuildAllPipelines calls. Guarded by m_rayTracingCollectionMutex.
    std::unordered_set<uint64_t> m_pendingOnDemandComputePSOs;


    ComPtr<IDxcUtils> pUtils;
    ComPtr<IDxcCompiler3> pCompiler;
	ComPtr<ID3D12PipelineState> debugPSO;
    ComPtr<ID3D12PipelineState> environmentConversionPSO;
    mutable std::shared_mutex m_cacheMutex; // shared: cache lookups; exclusive: inserts, rebuilds
    std::atomic<uint64_t> m_asyncPSOGeneration = 0;
    std::atomic<uint32_t> m_asyncPSOsPending = 0;
    mutable std::mutex m_livePipelineMutex;
    std::unordered_map<std::string, LivePipelineEntry> m_livePipelines;
    std::unordered_map<uint64_t, br::diagnostics::LiveJobInfo> m_liveJobs;
    std::deque<PendingPublication> m_pendingLivePublications;
    std::deque<PendingActivation> m_pendingLiveActivations;
    std::atomic<uint64_t> m_nextLiveJobId = 1;
    std::atomic<uint64_t> m_pipelineEpoch = 1;


    br::PipelineState BuildComputePipeline(const ComputeRecipe& recipe, const br::diagnostics::RecompileOptions* options = nullptr);
    br::PipelineState RegisterComputePipeline(br::PipelineState state, ComputeRecipe recipe);
    // discardRefused: when the device refuses stored libraries, delete them and build from source, once.
    br::PipelineState BuildRayTracingPipeline(const RayTracingPipelineRecipe& recipe, bool discardRefused = true);
    br::PipelineState RegisterPipeline(
        br::PipelineState state,
        std::string id,
        std::string displayName,
        br::extensions::PipelineKind kind,
        std::function<br::PipelineState()> rebuild);

    template <typename TCache, typename TPending, typename TKey, typename TFactory>
    const br::PipelineState* TryGetOrRequestPipelineState(
        TCache PSOManager::* cacheMember,
        TPending PSOManager::* pendingMember,
        const TKey& key,
        std::string_view taskName,
        TFactory&& factory)
    {
        {
            std::shared_lock lock(m_cacheMutex);
            auto& cache = this->*cacheMember;
            auto it = cache.find(key);
            if (it != cache.end()) {
                return &it->second;
            }
        }
        {
            std::scoped_lock lock(m_cacheMutex);
            auto& cache = this->*cacheMember;
            auto it = cache.find(key);
            if (it != cache.end()) {
                return &it->second;
            }
            auto& pending = this->*pendingMember;
            if (!pending.insert(key).second) {
                return nullptr;
            }
        }

        const uint64_t generation = m_asyncPSOGeneration.load(std::memory_order_acquire);
        // The cache hit above is the per-frame path; only a miss materializes the name.
        const std::string queueTaskName(taskName);
        m_asyncPSOsPending.fetch_add(1, std::memory_order_acq_rel);
        TaskSchedulerManager::GetInstance().Submit(
            // On-demand variants are explicit static/material publication
            // dependencies. Background priority can starve the final variant
            // behind the streaming work that is waiting for it, preventing
            // scene quiescence even after every other queue has drained.
            TaskLane::Streaming,
            TaskDomain::ShaderCompile,
            queueTaskName,
            [this,
                cacheMember,
                pendingMember,
                key,
                generation,
                taskName = std::string(taskName),
                factory = std::forward<TFactory>(factory)]() mutable {
                struct PendingRelease {
                    std::atomic<uint32_t>& pending;
                    ~PendingRelease() { pending.fetch_sub(1, std::memory_order_acq_rel); }
                } pendingRelease{ m_asyncPSOsPending };
                try {
                    br::PipelineState pipelineState = factory();
                    pipelineState = RegisterPipeline(
                        std::move(pipelineState),
                        taskName + ".key=" + std::to_string(std::hash<TKey>{}(key)),
                        taskName,
                        br::extensions::PipelineKind::Graphics,
                        [factory]() mutable {
                            return factory();
                        });
                    std::scoped_lock lock(m_cacheMutex);
                    if (generation != m_asyncPSOGeneration.load(std::memory_order_acquire)) {
                        return;
                    }

                    auto& pending = this->*pendingMember;
                    pending.erase(key);
                    auto& cache = this->*cacheMember;
                    cache.emplace(key, std::move(pipelineState));
                }
                catch (const std::exception& error) {
                    spdlog::error(
                        "Async PSO compilation failed: task='{}' keyHash={} error='{}'",
                        taskName,
                        std::hash<TKey>{}(key),
                        error.what());
                    std::scoped_lock lock(m_cacheMutex);
                    if (generation != m_asyncPSOGeneration.load(std::memory_order_acquire)) {
                        return;
                    }

                    auto& pending = this->*pendingMember;
                    pending.erase(key);
                }
                catch (...) {
                    spdlog::error(
                        "Async PSO compilation failed: task='{}' keyHash={} error='<non-standard exception>'",
                        taskName,
                        std::hash<TKey>{}(key));
                    std::scoped_lock lock(m_cacheMutex);
                    if (generation != m_asyncPSOGeneration.load(std::memory_order_acquire)) {
                        return;
                    }

                    auto& pending = this->*pendingMember;
                    pending.erase(key);
                }
            });

        return nullptr;
    }

    void CompileShader(const std::wstring& filename, 
        const std::wstring& entryPoint, 
        const std::wstring& target, 
        const DxcBuffer& ppBuffer,
        std::vector<DxcDefine> defines,
        bool emitSpirv,
        Microsoft::WRL::ComPtr<ID3DBlob>& shaderBlob);
	ShaderBundle CompileShadersForBackend(const ShaderInfoBundle& info, rhi::Backend backend);
	ShaderLibraryBundle CompileShaderLibraryForBackend(const ShaderLibraryInfo& libraryInfo, const std::vector<DxcDefine>& defines, rhi::Backend backend);

    void createRootSignature();

    std::vector<LPCWSTR> BuildArguments(
        const ShaderCompileOptions& opts,
        const std::filesystem::path& shaderDir,
        std::vector<std::wstring>& ownedArgs);

    ComPtr<IDxcResult> InvokeCompile(
        const DxcBuffer& srcBuffer,
        std::vector<LPCWSTR>& arguments,
        IDxcIncludeHandler* includeHandler,
        const std::wstring& filename,
        const std::wstring& entryPoint,
        const std::wstring& target);

    ComPtr<IDxcBlob> ExtractObject(
        IDxcResult* result,
        const std::wstring& filename,
        bool writeDebugArtifacts);

    void DumpCompiledShader(
        const std::wstring& filename,
        const std::wstring& entryPoint,
        const DxcBuffer& source,
        const std::vector<LPCWSTR>& args,
        IDxcBlob* object,
        bool emitSpirv);

    void WriteDebugArtifacts(
        IDxcResult* result,
        const std::filesystem::path& outDir,
        const std::wstring& baseName);

    // DXC preprocessing of one root, reading the root and every include through the shader store's tracker.
    Microsoft::WRL::ComPtr<ID3DBlob> PreprocessShaderSource(
        const std::wstring& filename,
        const std::wstring& entryPoint,
        const std::wstring& target,
        const std::vector<DxcDefine>& defines,
        bool emitSpirv,
        org::services::ShaderIncludeTracker& includes);

    friend class PSOManagerShaderBuild;
};

inline PSOManager& PSOManager::GetInstance() {
    static PSOManager instance;
    return instance;
}
