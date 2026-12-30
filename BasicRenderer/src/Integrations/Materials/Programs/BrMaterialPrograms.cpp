#include "Integrations/Materials/Programs/BrMaterialPrograms.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <format>
#include <mutex>
#include <set>
#include <span>
#include <string>
#include <unordered_set>

#include <spdlog/spdlog.h>

#include <BasicRenderer/Assets/CachePaths.h>
#include <BasicRenderer/Assets/MaterialOverlay.h>
#include <BasicRenderer/Diagnostics/ReadbackCaptures.h>
#include <ORGMaterials/MaterialDynamicRecord.h>
#include <ORGMaterials/MaterialEvaluation.h>
#include <ORGMaterials/Materials.h>
#include <ORGMaterials/ProviderLibrary.h>
#include <ORGMaterials/ProxyProgram.h>
#include <ORGMaterials/SurfaceContract.h>
#include <ORGMaterials/Graph/MaterialLibrary.h>
#include <ORGMaterials/Graph/MaterialProviders.h>

#include "BasicRenderer/Extensions/ShaderCompilationTypes.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodRasterPipelines.h"
#include "BasicRenderer/Pipeline/PSOFlags.h"
#include "BasicRenderer/Pipeline/RasterBucketFlags.h"
#include "Integrations/Materials/Evaluation/BrMaterialEvaluation.h"
#include "Integrations/Materials/MaterialDescriptionGraph.h"
#include "Integrations/Materials/Programs/BrProgramHostInterface.h"
#include "Integrations/Materials/Programs/BrMeshStreams.h"
#include "Integrations/Materials/Programs/BrProviderResources.h"
#include "Integrations/Terrain/BrTerrain.h"
#include "Pipeline/ShaderCompilation/RendererShaderStore.h"
#include "Render/MemoryIntrospectionAPI.h"
#include "Runtime/Publication/BrModulePublicationService.h"
#include "Runtime/Settings/RendererSettingsHelpers.h"
#include "Runtime/Settings/SettingsManager.h"

namespace br::render {

	using br::runtime::renderer_settings::ReadEnvironmentUnsigned;
	using br::runtime::renderer_settings::ReadTruthyEnvironmentFlag;

	namespace {
		// The defines of each program bin's key, by the program's index (thread-safe: pipelines compile off the acceptance domain).
		struct ProgramDefinesRegistry {
			std::mutex mutex;
			std::vector<std::vector<org::modules::PipelineShaderDefine>> defines;
			// Whether the program's bins take the host's evaluation debug dimensions (MaterialProgramBinding::hostEvaluationDebug).
			std::vector<bool> hostEvaluationDebug;
			// Forward/AVBOIT (stage 6): the forward bucket defines by forward slot - 1 (the program's index); empty: no forward slot.
			std::vector<std::vector<org::modules::PipelineShaderDefine>> forwardDefines;
			// Programmable coverage (OP6.3b): the coverage bucket defines by coverage slot - 1 (the program's index).
			std::vector<std::vector<org::modules::PipelineShaderDefine>> coverageDefines;
		};
		ProgramDefinesRegistry& Registry() {
			static ProgramDefinesRegistry registry;
			return registry;
		}
		// The binding table's family (BrMaterialProgramBindingRows): 0 before a table registered it.
		std::atomic<uint32_t> g_bindingsFamily{ 0 };
		std::atomic<uint32_t> g_forwardShadingFlags{ 0 };
		std::atomic<uint32_t> g_storedClosures{ 0 };
		std::atomic<bool> g_recordContributor{ false };
		// The programs published for the path tracer (stage 9).
		std::mutex g_pathTraceProgramsMutex;
		std::shared_ptr<const BrMaterialPathTracePrograms> g_pathTracePrograms = std::make_shared<BrMaterialPathTracePrograms>();
		// Whether a material row has listed its pixels for the compose pass (an object drawing it opted into a Field source; OP7.6).
		std::atomic<bool> g_composeRowsSeen{ false };
		// Material table rows whose CLod geometry has voxels (NoteBrMaterialVoxelGeometryRows): every row noted, and those noted
		// since the table last took them. A row is never forgotten: a reused row keeps the note, which costs at most a voxel
		// variant no pixel uses.
		struct VoxelRowRegistry {
			std::mutex mutex;
			std::unordered_set<uint32_t> rows;
			std::vector<uint32_t> fresh;
		};
		VoxelRowRegistry& VoxelRows() {
			static VoxelRowRegistry registry;
			return registry;
		}
		bool IsVoxelGeometryRow(uint32_t row) {
			auto& voxels = VoxelRows();
			std::scoped_lock lock(voxels.mutex);
			return voxels.rows.contains(row);
		}

		// The process's overlay sources (ORGMaterials/OverlaySources.h; MaterialOverlay.h), registered at any time (OP7.4): no
		// program's identity depends on them. A source is never changed or removed. The compose pass's Field pipelines
		// (org::materials::evaluation::ComposePipelineDescs; OP7.6) include one dispatch over every registered source, written once per
		// set (by its text): an object opting in or out compiles nothing.
		struct OverlaySourceRegistry {
			std::mutex mutex;
			std::shared_ptr<const ::org::materials::OverlaySourceSet> set = std::make_shared<::org::materials::OverlaySourceSet>();
			std::unordered_map<std::string, std::shared_ptr<const ::org::materials::ProgramDispatch>> dispatches; // by DispatchText
		};
		OverlaySourceRegistry& OverlaySources() {
			static OverlaySourceRegistry registry;
			return registry;
		}
		// The current sources, as one snapshot.
		std::shared_ptr<const ::org::materials::OverlaySourceSet> OverlaySourceSnapshot() {
			auto& registry = OverlaySources();
			std::scoped_lock lock(registry.mutex);
			return registry.set;
		}

		// A program bin's defines: the module's, BasicRenderer's program host (OD25: a shader that runs programs names its host), and
		// no embedded debug info (PSOManager.cpp, BR_SHADER_OMIT_DEBUG_INFO). Program bins are many and generated; debug info is
		// about a third of each compile (Materials_Cutover.md stage 5b, P3). BR_PROGRAM_SHADER_DEBUG_INFO=1 keeps it; the define
		// is in the store key, so either choice keeps its own artifacts.
		std::vector<org::modules::PipelineShaderDefine> HostProgramBinDefines(std::string_view includePath, const org::materials::graph::GeneratedProgram& source) {
			auto defines = ::org::materials::evaluation::ProgramBinDefines(includePath, source.ns);
			for (const auto& [name, value] : BrProgramHostInterface().defines)
				defines.push_back({ std::wstring(name.begin(), name.end()), std::wstring(value.begin(), value.end()) });
			static const bool keepDebugInfo = ReadTruthyEnvironmentFlag("BR_PROGRAM_SHADER_DEBUG_INFO");
			if (!keepDebugInfo) defines.push_back({ L"BR_SHADER_OMIT_DEBUG_INFO", L"1" });
			return defines;
		}

		// A forward bucket's defines (stage 6): the bin's, with the forward host in place of the evaluation entry.
		std::vector<org::modules::PipelineShaderDefine> ForwardDefinesFromBin(std::vector<org::modules::PipelineShaderDefine> defines) {
			std::erase_if(defines, [](const org::modules::PipelineShaderDefine& d) { return d.name == L"MATERIALS_EVALUATE_PROGRAM"; });
			defines.push_back({ L"BR_MATERIALS_FORWARD_PROGRAM", L"1" });
			// A thin sheet alone passes the background straight through in Q, so its lobe leaves that light out (slabSurface.hlsli). Here,
			// because the passes include the kernel by several ways before the shade interface.
			defines.push_back({ L"SLAB_SURFACE_STRAIGHT_THROUGH_APART", L"1" });
			return defines;
		}

		// A coverage bucket's defines (OP6.3b): the bin's, with the coverage host in place of the evaluation entry, and the raster
		// sample the program's coverage slice reads.
		std::vector<org::modules::PipelineShaderDefine> CoverageDefinesFromBin(std::vector<org::modules::PipelineShaderDefine> defines,
			const org::materials::graph::Program& program) {
			std::erase_if(defines, [](const org::modules::PipelineShaderDefine& d) { return d.name == L"MATERIALS_EVALUATE_PROGRAM"; });
			defines.push_back({ L"BR_MATERIALS_COVERAGE_PROGRAM", L"1" });
			defines.push_back({ L"CLOD_HOST_RASTER_SAMPLE_REQUIREMENTS", std::format(L"{:#x}u", BrCoverageRasterSampleRequirements(program)) });
			return defines;
		}

		// Which displacement dispatch the displacing passes run (SetBrMaterialDisplacementDispatchActive).
		struct DisplacementActive {
			std::mutex mutex;
			std::function<uint64_t()> active;
		};
		DisplacementActive& ActiveDisplacement() {
			static DisplacementActive active;
			return active;
		}

		// The procedural texture of a binding's file (materials_program_host.hlsli): MaterialsCodegenGpuTests' FileId, tagged.
		uint32_t Fnv32(std::string_view text) {
			uint32_t h = 0x811c9dc5u;
			for (const unsigned char c : text) {
				h ^= c;
				h *= 0x01000193u;
			}
			return h;
		}
		uint32_t AddressMode(const std::string& mode) { return mode == "clamp" ? 1u : mode == "mirror" ? 2u : mode == "constant" ? 3u : 0u; }
		constexpr uint32_t kProceduralTexture = 0x80000000u;
		std::vector<uint32_t> ReadbackWords(const ReadbackCaptureResult& result) {
			std::vector<uint32_t> words(result.data.size() / sizeof(uint32_t));
			if (!words.empty()) std::memcpy(words.data(), result.data.data(), words.size() * sizeof(uint32_t));
			return words;
		}

		// An image's bytes, for a publication intent.
		template <class T>
		org::modules::BufferIntent ImageIntent(const std::vector<T>& elements) {
			org::modules::BufferIntent intent;
			intent.elementCount = elements.size();
			intent.image.resize(elements.size() * sizeof(T));
			if (!elements.empty()) std::memcpy(intent.image.data(), elements.data(), intent.image.size());
			return intent;
		}
	} // namespace

	// The host's side of a runtime program (its index in the runtime): bins, pipelines and consumers.
	struct BrMaterialProgramTable::Program {
		const ::org::materials::RuntimeProgram* rt = nullptr; // the runtime's entry: source, name, record words, layouts, feedback
		uint64_t key = 0;     // the bin's key (MaterialBinKeys.h)
		uint32_t bin = UINT32_MAX;
		bool requested = false;
		org::modules::ModulePipeline pipeline;
		bool retired = false;      // the runtime retired it: bin released, pipeline dropped; the index is never reused
		bool live = false;         // a binding into its bin went live
		// Its providers read resource sets the attached graph's passes do not declare yet (BrProviderResources.h; OP8.2): nothing
		// of it is requested or goes live until they do.
		bool held = false;
		// Its shadow slices, coverage and displacement: whether one reads time, the per-frame values they read, the per-instance
		// values the coverage reads (a displacement reads none), and whether the coverage alone can change the drawn shape.
		struct Shape {
			bool timed = false, coverage = false;
			std::vector<std::string> values, objectValues;
		} shape;
		bool hostEvaluationDebug = false; // its binding's (MaterialProgramBinding::hostEvaluationDebug)
		// Gate variant bins (D193 (b); MaterialBinKeys.h kMaterialProgramGateVariant), by the gates an instance closes
		// (ProgramRuntime::ClosedGates): instances whose constants make the generated code skip a layer list apart from the others,
		// so one dispatch never mixes its code paths. A gate bin runs the program's pipeline and is live once published.
		struct GateBin {
			uint32_t bin = UINT32_MAX;
			bool live = false;
		};
		std::map<uint32_t, GateBin> gateBins;
		// The bin an instance closing `closed` lists under: its gate bin while live, else the program's.
		uint32_t BinFor(uint32_t closed) const {
			const auto found = gateBins.find(closed);
			return closed != 0u && found != gateBins.end() && found->second.live ? found->second.bin : bin;
		}
		// The Reyes patch and voxel variants (stage 3f), made at bind (stage 5b): Reyes for a displacing program, voxel for a
		// program bound to a material row whose CLod geometry has voxels (NoteBrMaterialVoxelGeometryRows).
		struct GeometryVariant {
			uint64_t flag = 0;  // kMaterialProgramReyesPatchGeometry or kMaterialProgramVoxelGeometry
			uint32_t bin = UINT32_MAX;
			bool wanted = false;
			bool live = false;  // built and published: bindings name its bin
			org::modules::ModulePipeline pipeline;
		};
		std::array<GeometryVariant, 2> geometryVariants{ { { kMaterialProgramReyesPatchGeometry }, { kMaterialProgramVoxelGeometry } } };
		uint32_t DisplacementCase() const { return rt->displacementCase; } // stage 4c2; 0: no displacement output, or masked
		uint32_t CoverageCase() const { return rt->coverageCase; }         // OP6.3c; 0: no programmable coverage
		// Forward/AVBOIT (stages 6 and 6c): a blended program's forward buckets, one per geometry key (the skinned bit), their raster
		// flags and AVBOIT pipelines.
		struct ForwardBucket {
			uint32_t flags = 0; // WithForwardProgram(two-sided? | skinned?, index + 1)
			bool acquired = false;
			uint32_t bucket = UINT32_MAX;	 // its index in the published buckets once live
			uint32_t published = UINT32_MAX; // its index in the published buckets once acquired, live or not (stage 14b's hold)
			org::modules::ModulePipeline occupancy, capture;
			// The shading pipeline for each host flag set (BrSwitchableHostPipelineFlagSets' order), all requested at acquisition.
			std::array<org::modules::ModulePipeline, 8> shading;
			// Deep visibility's capture for each set: it shades with the same kernel (stage 14b, DeepVisibilityOutput.hlsl).
			std::array<org::modules::ModulePipeline, 8> deepVisibility;
		};
		struct Forward {
			bool eligible = false;                // blended, no displacement, a slot in the raster flags
			std::array<ForwardBucket, 2> buckets; // without and with MaterialRasterFlagsSkinned
		} forward;
		// Programmable coverage (OP6.3b): a masked program's coverage buckets, one per geometry key, and every raster's pipeline.
		struct CoverageBucket {
			uint32_t flags = 0; // BrMaterialProgramCoverageFlags(two-sided?, skinned?, index + 1)
			bool acquired = false;
			uint32_t bucket = UINT32_MAX;    // its index in the published buckets once live
			uint32_t published = UINT32_MAX; // its index in the published buckets once acquired, live or not
			std::array<org::modules::ModulePipeline, 2> visibility; // without and with CLOD_RASTER_SINGLE_VIEW
			org::modules::ModulePipeline shadow, software, softwareShadow;
			bool Ready() const {
				return visibility[0].Ready() && visibility[1].Ready() && shadow.Ready() && software.Ready() && softwareShadow.Ready();
			}
		};
		struct Coverage {
			bool eligible = false;                 // masked, programmable coverage, a slot in the raster flags
			std::array<CoverageBucket, 2> buckets; // without and with MaterialRasterFlagsSkinned
		} coverage;
		// Ray-traced reflections (stage 7): the ray hit variant, requested at the first commit; live once built.
		org::modules::ModulePipeline rayHit;
		bool rayHitLive = false;
	};

	namespace {
		// Commits a program stays with no instance before its bin is released: at 60 commits a second, about 10 s, so content that
		// streams out and back in soon keeps its pipeline. It also puts the release well after the upload that cleared the last
		// binding into the bin, so no frame still classifies pixels into a slot that another key takes.
		// BR_MATERIAL_PROGRAM_RETIRE_COMMITS overrides it (tests: the lifetime scenario uses a short grace).
		uint32_t RetireIdleCommits() {
			static const uint32_t commits = [] {
				const uint64_t parsed = ReadEnvironmentUnsigned("BR_MATERIAL_PROGRAM_RETIRE_COMMITS").value_or(0u);
				// At least 8: past the frames in flight, so the reclaimed slot is free of any recording (registry Reclaim).
				return parsed > 0u ? (std::max)(8u, static_cast<uint32_t>(parsed)) : 600u;
			}();
			return commits;
		}

		std::mutex g_lastStatsMutex;
		BrMaterialProgramTableStats g_lastStats;
	}

	void BrMaterialModuleLog(::org::materials::LogLevel level, const std::string& message) {
		switch (level) {
		case ::org::materials::LogLevel::Info: spdlog::info("{}", message); break;
		case ::org::materials::LogLevel::Warn: spdlog::warn("{}", message); break;
		case ::org::materials::LogLevel::Error: spdlog::error("{}", message); break;
		}
	}

	const org::materials::graph::HlslOptions& MaterialProgramHlslOptions() { return BrMaterialProgramSources().Hlsl(); }

	::org::materials::ProgramSourceStore& BrMaterialProgramSources() {
		// The generator options of every program this process generates, read once (the store's identity carries them). Test
		// switch (D193 (b)): BR_TEST_NO_RUNTIME_GATES=1 generates programs without runtime gates; their text differs, so they
		// have their own files, and the archive of a gated preprocess is not this launch's (its sets are not used).
		static ::org::materials::ProgramSourceStore store(br::shaderstore::SourceRoot() / L"generated", GetCacheRootPath() / L"shaders", BrMaterialModuleLog, [] {
			org::materials::graph::HlslOptions hlsl;
			hlsl.runtimeGates = !br::runtime::renderer_settings::ReadTruthyEnvironmentFlag("BR_TEST_NO_RUNTIME_GATES");
			return hlsl;
		}());
		// The archive's resource union names every set the preprocess's registries read; this launch declares those its own
		// registered providers name (a launch without the demo splats does not declare theirs). OP9.7. ContentProgramProviders
		// registers the renderer's own first (EnsureBrMaterialProviders, which does not use the store): a seed before them would
		// drop the terrain's sets while the seeded displacement dispatch calls the terrain program.
		static const bool filtered = [] {
			store.SetResourceFilter([](std::string_view set) {
				const auto registry = ContentProgramProviders();
				return registry && ProviderRegistryNamesResourceSet(*registry, set);
			});
			return true;
		}();
		(void)filtered;
		// Program files of the version-keyed naming (before generator 22) and dispatches over them: the compile manifest's replay
		// skips the pipelines that name them (they are never requested again).
		static const bool retiredCheck = [] {
			br::RegisterRetiredSourceCheck(org::materials::graph::kProgramsIncludePrefix, &::org::materials::ProgramSourceStore::Retired);
			// And those of programs nothing asks for any more, once a preprocess has judged them (JudgeKnownPrograms).
			br::RegisterUnwantedSourceCheck(org::materials::graph::kProgramsIncludePrefix,
				[](const std::filesystem::path& file) { return !store.Current(file); });
			return true;
		}();
		(void)retiredCheck;
		return store;
	}

	std::shared_ptr<const BrMaterialDisplacementDispatch> BrMaterialDisplacementDispatchTarget() { return BrMaterialProgramSources().DisplacementTarget(); }

	void SetBrMaterialDisplacementDispatchActive(std::function<uint64_t()> active) {
		auto& registry = ActiveDisplacement();
		std::scoped_lock lock(registry.mutex);
		registry.active = std::move(active);
	}

	std::shared_ptr<const BrMaterialCoverageDispatch> BrMaterialCoverageDispatchTarget() { return BrMaterialProgramSources().CoverageTarget(); }

	std::vector<org::modules::PipelineShaderDefine> BrMaterialCoverageDispatchDefines() {
		const auto dispatch = BrMaterialCoverageDispatchTarget();
		return dispatch ? BrMaterialCoverageDispatchDefines(*dispatch) : std::vector<org::modules::PipelineShaderDefine>{};
	}

	std::vector<org::modules::PipelineShaderDefine> BrMaterialCoverageDispatchDefines(const BrMaterialCoverageDispatch& dispatch) {
		// Every raster sample field a programmable coverage may read: a ray hit fills the ones its row asks for (record.coverage.y).
		// Set here, not in the shader: a pass may include clodRasterSample.hlsli before the ray hit hook.
		return { { kMaterialCoverageDispatchDefine, dispatch.defineValue }, { L"CLOD_HOST_RASTER_SAMPLE_REQUIREMENTS", L"0xFFu" } };
	}

	namespace {
		std::atomic<int64_t> g_rayTranslucentRows{ 0 };
		std::atomic<int32_t> g_contentCompiles{ 0 };
	}

	void AddBrMaterialRayTranslucentRows(int64_t delta) { g_rayTranslucentRows.fetch_add(delta, std::memory_order_relaxed); }

	void AddBrMaterialContentCompiles(int32_t delta) { g_contentCompiles.fetch_add(delta, std::memory_order_acq_rel); }

	bool BrMaterialRayTranslucentRows() { return g_rayTranslucentRows.load(std::memory_order_relaxed) > 0; }

	std::vector<org::modules::PipelineShaderDefine> BrMaterialRayHitDefines() {
		const auto dispatch = BrMaterialCoverageDispatchTarget();
		return BrMaterialRayHitDefines(dispatch.get(), BrMaterialRayTranslucentRows());
	}

	std::vector<org::modules::PipelineShaderDefine> BrMaterialRayHitDefines(const BrMaterialCoverageDispatch* dispatch, bool translucentRows) {
		std::vector<org::modules::PipelineShaderDefine> out = dispatch ? BrMaterialCoverageDispatchDefines(*dispatch) : std::vector<org::modules::PipelineShaderDefine>{};
		out.push_back({ kMaterialRayTranslucentRowsDefine, translucentRows ? L"1" : L"0" });
		return out;
	}

}

namespace br::diagnostics {
	MaterialProgramStats LastMaterialProgramStats() {
		using namespace br::render;
		const int32_t compiling = (std::max)(g_contentCompiles.load(std::memory_order_acquire), 0);
		std::scoped_lock lock(g_lastStatsMutex);
		MaterialProgramStats stats = g_lastStats;
		stats.pendingRows += static_cast<uint32_t>(compiling);
		return stats;
	}
}

namespace br::render {
	uint64_t BrMaterialTableMinCapacity() {
		static const uint64_t value = ReadEnvironmentUnsigned("BR_MATERIAL_PROGRAM_TABLE_MIN_CAPACITY").value_or(0u);
		return value;
	}


	std::vector<org::modules::PipelineShaderDefine> BrMaterialProgramDefines(uint64_t key) {
		if (!IsMaterialProgramBinKey(key)) return {};
		auto& registry = Registry();
		std::scoped_lock lock(registry.mutex);
		const uint64_t index = key & 0xFFFFFFFFull;
		if (index >= registry.defines.size()) return {};
		std::vector<org::modules::PipelineShaderDefine> defines = registry.defines[index];
		// A host geometry variant (stage 3f): CLod's fetch and the program host's resolve take that representation's path.
		if ((key & kMaterialProgramReyesPatchGeometry) != 0u) defines.push_back({ L"PSO_CLOD_REYES_PATCH", L"1" });
		if ((key & kMaterialProgramVoxelGeometry) != 0u) defines.push_back({ L"PSO_CLOD_VOXEL", L"1" });
		if ((key & kMaterialProgramRayHitGeometry) != 0u) defines.push_back({ L"PSO_CLOD_RAY_HIT", L"1" });
		return defines;
	}

	bool BrMaterialProgramHasHostEvaluationDebug(uint64_t key) {
		if (!IsMaterialProgramBinKey(key)) return false;
		auto& registry = Registry();
		std::scoped_lock lock(registry.mutex);
		const uint64_t index = key & 0xFFFFFFFFull;
		return index < registry.hostEvaluationDebug.size() && registry.hostEvaluationDebug[index];
	}

	std::vector<org::modules::PipelineShaderDefine> BrMaterialProgramForwardDefines(uint32_t slot) {
		auto& registry = Registry();
		std::scoped_lock lock(registry.mutex);
		if (slot == 0u || slot - 1u >= registry.forwardDefines.size()) return {};
		return registry.forwardDefines[slot - 1u];
	}

	uint32_t BrMaterialProgramForwardFlags(bool twoSided, bool skinned, uint32_t slot) {
		MaterialRasterFlags flags = twoSided ? MaterialRasterFlagsDoubleSided : MaterialRasterFlagsNone;
		if (skinned) flags |= MaterialRasterFlagsSkinned;
		return WithForwardProgram(flags, slot);
	}

	std::vector<org::modules::PipelineShaderDefine> BrMaterialProgramCoverageDefines(uint32_t slot) {
		auto& registry = Registry();
		std::scoped_lock lock(registry.mutex);
		if (slot == 0u || slot - 1u >= registry.coverageDefines.size()) return {};
		return registry.coverageDefines[slot - 1u];
	}

	uint32_t BrMaterialProgramCoverageFlags(bool twoSided, bool skinned, uint32_t slot) {
		MaterialRasterFlags flags = MaterialRasterFlagsAlphaTest | MaterialRasterFlagsCoverageProgram;
		if (twoSided) flags |= MaterialRasterFlagsDoubleSided;
		if (skinned) flags |= MaterialRasterFlagsSkinned;
		return WithForwardProgram(flags, slot);
	}

	uint32_t BrMaterialProgramKeyFlags(bool alphaTest, bool twoSided) {
		MaterialRasterFlags flags = MaterialRasterFlagsNone;
		if (alphaTest) flags |= MaterialRasterFlagsAlphaTest;
		if (twoSided) flags |= MaterialRasterFlagsDoubleSided;
		return flags;
	}

	uint32_t BrCoverageRasterSampleRequirements(const org::materials::graph::Program& program) {
		// CLodShaders/include/clodRasterSample.hlsli's bits.
		constexpr uint32_t kSamplePosition = 0x1u, kSampleInstance = 0x2u, kSampleColor = 0x4u, kSampleNormal = 0x8u, kSampleUvSet0 = 0x10u,
			kSampleUvSets = 0xF0u;
		const org::materials::graph::ProgramSlice* slice = program.FindSlice("coverage");
		if (!slice || !slice->present) return 0u;
		const uint32_t bits = slice->requirements.bits;
		uint32_t sample = 0u;
		// World values (position, the geometric normal, the view direction) need the instance's model.
		if ((bits & (org::materials::graph::kRequirePosition | org::materials::graph::kRequireNormal | org::materials::graph::kRequireTangent | org::materials::graph::kRequireView |
			org::materials::graph::kRequireViewTangent)) != 0u)
			sample |= kSamplePosition | kSampleInstance;
		// The shading's normal and tangent frame: the interpolated vertex normal, with the position's and UV sets' gradients.
		if ((bits & (org::materials::graph::kRequireNormal | org::materials::graph::kRequireTangent | org::materials::graph::kRequireViewTangent)) != 0u) sample |= kSampleNormal;
		if ((bits & org::materials::graph::kRequireColor) != 0u) sample |= kSampleColor;
		if ((bits & org::materials::graph::kRequireInstance) != 0u) sample |= kSampleInstance;
		// Per-instance constants are found by the instance's stable scene id (MaterialsHostStableSceneId).
		if (!program.Constants(org::materials::graph::ConstantClass::PerInstance).slots.empty()) sample |= kSampleInstance;
		if ((bits & org::materials::graph::kRequireTexcoord) != 0u) {
			uint32_t sets = 0u;
			const auto note = [&](const std::string& name) {
				if (name.size() == 3 && name.compare(0, 2, "uv") == 0 && name[2] >= '0' && name[2] <= '3')
					sets |= kSampleUvSet0 << (name[2] - '0');
				if (name == "texcoord") sets |= kSampleUvSet0;
			};
			for (const std::string& name : slice->providers) note(name);
			for (const std::string& name : slice->requirements.streams) note(name);
			sample |= sets != 0u ? sets : kSampleUvSets; // a UV read the names do not place reads every set
		}
		return sample;
	}

	bool BrMaterialProgramHasCoverageBuckets(const org::materials::graph::Program& program) {
		return program.alphaMode == org::materials::graph::AlphaMode::Mask && program.coverage.cls == org::materials::graph::CoverageClass::Programmable;
	}

	uint32_t RegisterBrMaterialCoveragePrecompileSlot(const std::vector<org::modules::PipelineShaderDefine>& binDefines,
		const org::materials::graph::Program& program) {
		auto& registry = Registry();
		std::scoped_lock lock(registry.mutex);
		registry.coverageDefines.push_back(CoverageDefinesFromBin(binDefines, program));
		return static_cast<uint32_t>(registry.coverageDefines.size());
	}

	uint32_t RegisterBrMaterialForwardPrecompileSlot(const std::vector<org::modules::PipelineShaderDefine>& binDefines) {
		auto& registry = Registry();
		std::scoped_lock lock(registry.mutex);
		registry.forwardDefines.push_back(ForwardDefinesFromBin(binDefines));
		return static_cast<uint32_t>(registry.forwardDefines.size());
	}

	uint64_t RegisterBrMaterialProgramPrecompileKey(std::vector<org::modules::PipelineShaderDefine> binDefines, bool proxy) {
		if (proxy) binDefines.push_back({ L"MATERIALS_PROGRAM_PROXY", L"1" });
		auto& registry = Registry();
		std::scoped_lock lock(registry.mutex);
		registry.defines.push_back(std::move(binDefines));
		return kMaterialProgramBinFlag | static_cast<uint64_t>(registry.defines.size() - 1u);
	}

	void SetBrMaterialForwardShadingFlags(uint32_t hostPipelineFlags) { g_forwardShadingFlags.store(hostPipelineFlags, std::memory_order_release); }

	std::span<const uint32_t> BrSwitchableHostPipelineFlagSets() {
		static const std::array<uint32_t, 8> sets = [] {
			static constexpr std::array<uint32_t, 3> kBits{ PSOFlags::PSO_IMAGE_BASED_LIGHTING, PSOFlags::PSO_CLUSTERED_LIGHTING,
				PSOFlags::PSO_SCREENSPACE_REFLECTIONS };
			std::array<uint32_t, 8> out{};
			for (uint32_t mask = 0; mask < out.size(); ++mask) {
				for (size_t bit = 0; bit < kBits.size(); ++bit) {
					if (mask & (1u << bit)) out[mask] |= kBits[bit];
				}
			}
			return out;
		}();
		return sets;
	}

	size_t RestoreArchivedMaterialProgramSources() { return BrMaterialProgramSources().RestoreArchived(); }

	void PruneGeneratedMaterialProgramSources() {
		using Store = ::org::materials::ProgramSourceStore;
		try {
			auto& store = BrMaterialProgramSources();
			const auto plan = store.PlanPrune(::org::materials::kProgramPruneMinAge, {}, Store::PruneScope::Generated);
			if (!plan.files.empty()) store.Prune(plan);
		} catch (const std::exception& e) {
			spdlog::warn("Material programs: the generated folder was not pruned: {}", e.what());
		}
	}

	void EnsureBrMaterialProviders() {
		static std::once_flag once;
		std::call_once(once, [] {
			auto& providers = ::org::materials::Providers();
			org::materials::graph::ProviderRegistry host;
			org::materials::graph::RegisterHostProviders(host);
			// BasicRenderer's own per-sample values (materials_program_host.hlsli MaterialsHostInput): the parallax scale and fade
			// the converter names in orgm_openpbr_surface's arguments (MaterialDescriptionGraph.h).
			for (const char* name : { br::materials::kParallaxScaleInput, br::materials::kParallaxFadeInput }) {
				org::materials::graph::ProviderRegistration p;
				p.name = name;
				p.type = { org::materials::graph::BaseType::Float, org::materials::graph::Space::None };
				p.requirements.bits = org::materials::graph::kRequireView | org::materials::graph::kRequirePosition;
				host.Register(std::move(p));
			}
			// The renderer's displacement scales, settings the frame constants carry: the same value at every sample.
			for (const char* name : { br::materials::kDisplacementScaleInput, br::materials::kTerrainDisplacementScaleInput }) {
				org::materials::graph::ProviderRegistration p;
				p.name = name;
				p.type = { org::materials::graph::BaseType::Float, org::materials::graph::Space::None };
				p.domain = org::materials::graph::ProviderDomain::Field;
				host.Register(std::move(p));
			}
			if (const auto registered = providers.Register(host); !registered.Ok())
				spdlog::error("Material programs: the host's providers do not register:\n{}", org::materials::graph::FormatDiagnostics(registered.diagnostics));
			// The modules' provider libraries (OP8.2): the paths their options name, loaded before anything compiles, here and in
			// the preprocess (from their documents with MaterialX, else their serialized forms). The terrain module's surface
			// nodes.
			EnsureBrProviderLibraryReader();
			RegisterBrTerrainProviders();
		});
	}

	std::shared_ptr<const org::materials::graph::ProviderRegistry> ContentProgramProviders() {
		EnsureBrMaterialProviders();
		return ::org::materials::Providers().Snapshot();
	}

	const org::materials::graph::BudgetPreset& MaterialQualityTier() {
		static const org::materials::graph::BudgetPreset tier = [] {
			const auto presets = org::materials::graph::DefaultBudgetPresets();
			const std::string name = br::runtime::renderer_settings::ReadEnvironmentString("BR_MATERIAL_QUALITY").value_or("");
			if (name.empty()) return presets.front();
			for (const auto& preset : presets) {
				if (preset.name != name) continue;
				spdlog::info("Material programs: quality tier '{}' ({} closures, {} covers, {} record bytes)", name, preset.budget.closures,
					preset.budget.covers, preset.budget.recordBytes);
				return preset;
			}
			spdlog::warn("Material programs: BR_MATERIAL_QUALITY='{}' is not a quality tier (high, medium, low); '{}' is used", name, presets.front().name);
			return presets.front();
		}();
		return tier;
	}

	// BR_MATERIAL_BAKE_FITS=0: the kernel runs every fit itself (a check of the baked fits, Program::bakedFit).
	static bool BakeMaterialFits() {
		static const bool bake = br::runtime::renderer_settings::ReadEnvironmentString("BR_MATERIAL_BAKE_FITS").value_or("1") != "0";
		return bake;
	}

	const org::materials::graph::CompileOptions& MaterialProgramPlainOptions() {
		static const org::materials::graph::CompileOptions options = [] {
			org::materials::graph::CompileOptions o;
			o.tables = &org::materials::slab::BakedSlabTables();
			o.quality = MaterialQualityTier().name;
			o.bakeFits = BakeMaterialFits();
			return o;
		}();
		return options;
	}

	const org::materials::graph::CompileOptions& ContentProgramOptions() {
		static const org::materials::graph::CompileOptions options = [] {
			org::materials::graph::CompileOptions o;
			o.families.push_back(org::materials::graph::library::OpenPBRSurfaceFamily());
			o.families.push_back(org::materials::graph::library::GltfMaterialFamily());
			o.quality = MaterialQualityTier().name;
			o.bakeFits = BakeMaterialFits();
			// No overlay shapes: a program's compose plans are the runtime's, per registered source (ProgramRuntime; OP7.6).
			return o;
		}();
		return options;
	}

	const org::materials::graph::CompileOptions& ContentMaximalProgramOptions() {
		static const org::materials::graph::CompileOptions options = [] {
			org::materials::graph::CompileOptions o = ContentProgramOptions();
			o.familyMaximal = true;
			return o;
		}();
		return options;
	}

	bool RegisterMaterialOverlaySource(::org::materials::OverlaySourceDesc source, std::string* error) {
		auto& registry = OverlaySources();
		std::scoped_lock lock(registry.mutex);
		const std::string name = source.name;
		auto next = std::make_shared<::org::materials::OverlaySourceSet>(*registry.set);
		std::string why;
		if (!next->Add(std::move(source), &why)) {
			if (error) *error = why;
			spdlog::error("Material programs: overlay source '{}': {}", name, why);
			return false;
		}
		registry.set = std::move(next);
		spdlog::info("Material programs: overlay source '{}' registered", name);
		return true;
	}

	std::shared_ptr<const ::org::materials::OverlaySourceSet> MaterialOverlaySources() { return OverlaySourceSnapshot(); }

	std::vector<org::modules::PipelineShaderDefine> BrMaterialComposeFieldDefines() {
		auto& registry = OverlaySources();
		std::scoped_lock lock(registry.mutex);
		if (registry.set->Empty()) return {};
		const std::string text = registry.set->DispatchText();
		auto& made = registry.dispatches[text];
		if (!made) {
			std::string error;
			made = BrMaterialProgramSources().WriteOverlayDispatch(text, registry.set->Sources().size(), error);
			if (!made) {
				spdlog::error("Material programs: cannot write the overlay dispatch ({}); Field sources do not compose", error);
				registry.dispatches.erase(text);
				return {};
			}
			spdlog::info("Material programs: overlay dispatch {:016x} over {} source(s)", made->id, registry.set->Sources().size());
		}
		// The program host's defines (BrProgramHostInterface), without debug info as a program bin's (HostProgramBinDefines).
		std::vector<org::modules::PipelineShaderDefine> host;
		for (const auto& [name, value] : BrProgramHostInterface().defines)
			host.push_back({ std::wstring(name.begin(), name.end()), std::wstring(value.begin(), value.end()) });
		host.push_back({ L"BR_SHADER_OMIT_DEBUG_INFO", L"1" });
		// BR_OVERLAY_CHECK_BOUND=1: a blended pixel whose source's band test would have dropped it glows magenta (materialOverlayCompose.hlsl).
		if (const char* check = std::getenv("BR_OVERLAY_CHECK_BOUND"); check && check[0] == '1')
			host.push_back({ L"MATERIALS_COMPOSE_CHECK_BOUND", L"1" });
		return ::org::materials::evaluation::FieldComposeDefines(std::move(host), L"MaterialsHost/materials_compose.hlsli", made->defineValue);
	}

	std::vector<org::modules::PipelineShaderDefine> ContentProgramBinDefines(const org::materials::graph::GeneratedProgram& source) {
		return HostProgramBinDefines(source.includePath, source);
	}

	ContributorProgramHost GetContributorProgramHost() {
		ContributorProgramHost host;
		host.providers = ContentProgramProviders();
		host.options.compile = ContentProgramOptions();
		host.options.store = &BrMaterialProgramSources();
		// Known usage under the content programs' options name (the preprocess maps "content" back).
		host.options.usageOptions = "content";
		// A program bin's host defines (HostProgramBinDefines without the module's): the program host interface's, then the
		// debug-info switch. The contributor names its own program host (the module drops MATERIALS_PROGRAM_HOST_FILE), and
		// contributors do not compose (W25).
		auto defines = HostProgramBinDefines({}, {});
		const size_t moduleDefines = ::org::materials::evaluation::ProgramBinDefines({}, {}).size();
		host.options.hostDefines.assign(defines.begin() + static_cast<std::ptrdiff_t>(moduleDefines), defines.end());
		return host;
	}

	namespace {
		// The module's proxy program (ORGMaterials/ProxyProgram.h), compiled with the content programs' providers and options, and
		// its binding.
		struct ProxyProgramState {
			::org::materials::ProxyProgram program;
			MaterialProgramBinding binding;
			ProxyProgramState() : program(*ContentProgramProviders(), ContentProgramOptions(), BrMaterialProgramSources().Hlsl()) {
				if (!program.Ok()) return;
				const ::org::materials::ProgramSource& source = program.Source();
				binding = { source.material, source.program, source.instance, source.source };
				for (const std::string& argument : program.Unslotted()) {
					spdlog::warn("Material programs: the proxy program has no slot for argument {}; it keeps the default", argument);
				}
			}
		};
		const ProxyProgramState& ProxyProgram() {
			static const ProxyProgramState state;
			return state;
		}
	} // namespace

	const MaterialProgramBinding* BrMaterialProxyProgram() {
		const ProxyProgramState& proxy = ProxyProgram();
		if (!proxy.program.Ok()) {
			static std::once_flag reported;
			std::call_once(reported, [&] { spdlog::error("Material programs: the proxy program does not compile: {}", proxy.program.Error()); });
			return nullptr;
		}
		return &proxy.binding;
	}

	std::optional<org::materials::graph::Instance> MakeBrMaterialProxyInstance(const org::materials::graph::library::OpenPBRSurfaceArguments& arguments) {
		return ProxyProgram().program.MakeInstance(arguments);
	}

	uint32_t BrMaterialProgramBindingRows(const PublishedRendererState* state) {
		const uint32_t family = g_bindingsFamily.load(std::memory_order_acquire);
		return family == 0u ? 0u : static_cast<uint32_t>(BrModulePublicationService::ElementCount(state, family));
	}
	void NoteBrMaterialVoxelGeometryRows(std::span<const uint32_t> materialRows) {
		auto& voxels = VoxelRows();
		std::scoped_lock lock(voxels.mutex);
		for (const uint32_t row : materialRows) {
			if (voxels.rows.insert(row).second) voxels.fresh.push_back(row);
		}
	}
	uint32_t BrMaxStoredClosures() {
		return g_recordContributor.load(std::memory_order_acquire) ? UINT32_MAX : g_storedClosures.load(std::memory_order_acquire);
	}
	void NoteBrSurfaceRecordContributor() { g_recordContributor.store(true, std::memory_order_release); }

	bool BrMaterialComposeRowsSeen() { return g_composeRowsSeen.load(std::memory_order_acquire); }

	std::shared_ptr<const BrMaterialPathTracePrograms> BrMaterialPathTraceProgramSet() {
		std::scoped_lock lock(g_pathTraceProgramsMutex);
		return g_pathTracePrograms;
	}

	BrMaterialProgramTable::BrMaterialProgramTable(std::shared_ptr<BrModulePublicationService> publication,
		std::shared_ptr<::org::materials::Module> module)
		: m_runtime(::org::materials::ProgramRuntime::Config{ .retireIdleCommits = RetireIdleCommits(), .hostFreesInstances = true }), m_publication(std::move(publication)),
		  m_module(std::move(module)) {
		if (!m_publication) throw std::runtime_error("the material program table needs the renderer's module publication service");
		if (!m_module) throw std::runtime_error("the material program table needs the materials module");
		// The table's families in the module's program storage group (BrMaterialPrograms.h), at the capacities the tables started
		// with before.
		{
			struct FamilySpec { HostFamily family; std::string_view name; uint32_t stride; uint64_t capacity; };
			const FamilySpec specs[] = {
				{ kRowRecords, program_res::RowRecords, sizeof(RowRecord), 1024u },
				{ kBucketFlags, program_res::BucketFlags, sizeof(uint32_t), 64u },
				{ kMeshStreams, program_res::MeshStreams, sizeof(uint32_t), 64u },
			};
			const uint64_t forced = BrMaterialTableMinCapacity();
			for (const FamilySpec& spec : specs) {
				org::modules::BufferFamilyDesc desc;
				desc.name = std::string(spec.name);
				desc.elementStride = spec.stride;
				desc.growth = org::services::GrowthPolicy::Doubling(forced != 0u ? forced : spec.capacity);
				m_hostFamilies[spec.family] = m_module->RegisterProgramHostFamily(std::move(desc));
				m_hostResolvers[spec.family] = m_publication->Resolver(m_hostFamilies[spec.family]);
			}
			g_bindingsFamily.store(m_hostFamilies[kRowRecords], std::memory_order_release);
			if (forced != 0u) spdlog::info("Material programs: published tables start at {} elements (BR_MATERIAL_PROGRAM_TABLE_MIN_CAPACITY)", forced);
		}
		// Every table starts zeroed: no binding, no bin with records.
		m_binRecordWords.assign(256u, 0u);
		m_pixelReadback = std::make_shared<WordsReadback>();
		// The group's first images: no row bound, displacing, in a forward bucket, listing ray hits or with a proxy instance; no
		// instance. Frames wait for their publication (BrModulePublicationService::Ready).
		m_dirty = true;
		Upload();
	}

	BrMaterialProgramTable::~BrMaterialProgramTable() = default;

	void BrMaterialProgramTable::AddResources(ResourceMap&, ResolverMap& resolvers) const {
		resolvers[program_res::RowRecords] = m_hostResolvers[kRowRecords];
		resolvers[program_res::BucketFlags] = m_hostResolvers[kBucketFlags];
		resolvers[program_res::MeshStreams] = m_hostResolvers[kMeshStreams];
	}

	void BrMaterialProgramTable::EnsureBinCapacity(uint32_t bins) {
		if (bins <= m_binRecordWords.size()) return;
		m_binRecordWords.resize(bins, 0u);
		m_dirty = true;
		Upload();
	}

	std::string BrMaterialProgramTable::Bind(const MaterialProgramBinding& binding, const std::vector<uint32_t>& materialRows) {
		if (!binding.program || !binding.source.ok) return "the program did not compile or generate";
		if (!binding.program->fitted || binding.program->fits.empty()) return "the program has no fit plans (the kernel needs them)";
		if (materialRows.empty()) return "no material in use is named '" + binding.material + "'";
		std::string error;
		const uint32_t programIndex = EnsureProgram(binding, error);
		if (programIndex == UINT32_MAX) return error;

		// The instance: textures are the procedural fixture textures (fixture documents name placeholder files;
		// materials_program_host.hlsli). Streams are the host's, per mesh (OP8.3).
		const auto resolve = [](uint32_t, const org::materials::graph::RoleBinding& role) {
			::org::materials::ProgramTextureBinding t;
			t.descriptorIndex = kProceduralTexture | (Fnv32(role.file) % 997u + 1u);
			t.samplerIndex = AddressMode(role.uaddressmode) | (AddressMode(role.vaddressmode) << 4u);
			return t;
		};
		::org::materials::InstanceHandle instance;
		try {
			instance = AddInstance(programIndex, binding, resolve);
		} catch (const std::exception& e) {
			return e.what();
		}
		for (const uint32_t row : materialRows) {
			DropPendingRow(row);
			SetBrMaterialRowStreams(row, binding.source.streams); // the missing-stream report and the stream table (OP8.3)
			m_scriptedRows.insert(row); // content offers and results for the row no longer replace it
		}
		AddInstanceUse(instance); // the pending binding's
		m_pending.push_back({ programIndex, instance, materialRows });
		m_dirty = true;
		spdlog::info("Material programs: '{}' bound to {} material row(s), program {} ({} record words, {} closures after the fit)",
			binding.material, materialRows.size(), programIndex, m_programs[programIndex]->rt->recordWords,
			m_programs[programIndex]->rt->closures);
		return {};
	}

	uint32_t BrMaterialProgramTable::EnsureProgram(const MaterialProgramBinding& binding, std::string& error) {
		// One table entry per generated program: the runtime registers it, writing its file and archive copy and joining its
		// displacement case to the dispatch (stage 4c2); the host's side by the same index.
		const std::string fileKey = binding.source.fileName;
		if (const uint32_t found = m_runtime.Find(fileKey); found != ::org::materials::kNoProgram) return found;
		UpdateHostValueRanges(); // before the runtime checks that a displacing slice has a bound
		// Known usage (OP9.7): the runtime records the program's source, so the next preprocess compiles it again.
		const auto registration = m_runtime.Register({ binding.material, binding.program, binding.instance, binding.source, binding.sourceGraph,
														 binding.compileOptions, binding.hostEvaluationDebug },
			BrMaterialProgramSources());
		if (registration.program == ::org::materials::kNoProgram) {
			error = registration.error;
			return UINT32_MAX;
		}
		if (!registration.archiveError.empty()) {
			// The archive only lets a later preprocess warm the program; the binding does not depend on it.
			static std::once_flag reported;
			std::call_once(reported, [&] {
				spdlog::warn("Material programs: cannot archive '{}' beside the compile manifest ({}); a preprocess will not warm it",
					binding.source.fileName, registration.archiveError);
			});
		}
		for (const auto& [level, message] : registration.notes) BrMaterialModuleLog(level, message);
		const uint32_t programIndex = registration.program;
		spdlog::info("Material programs: program {} is {} (first bound for '{}')", programIndex, fileKey, binding.material);
		if (programIndex != m_programs.size()) throw std::logic_error("the program table and the runtime disagree on program indices");
		auto program = std::make_unique<Program>();
		program->rt = &m_runtime.Program(programIndex);
		program->key = kMaterialProgramBinFlag | programIndex;
		{
			// The module's defines for the program (its file and namespace) and this host's (MATERIALS_PROGRAM_HOST_FILE, debug info).
			auto& registry = Registry();
			std::scoped_lock lock(registry.mutex);
			if (registry.defines.size() <= programIndex) registry.defines.resize(programIndex + 1u);
			registry.defines[programIndex] = HostProgramBinDefines(program->rt->includePath, binding.source);
			if (registry.hostEvaluationDebug.size() <= programIndex) registry.hostEvaluationDebug.resize(programIndex + 1u, false);
			// The host's debug dimensions: the binding's (the terrain's), or a program whose reads note their defaults (the provider
			// defaults view, materialProgramEvaluation.hlsli).
			registry.hostEvaluationDebug[programIndex] = binding.hostEvaluationDebug || binding.source.notesDefaults;
			// The proxy's bins also serve rows bound to programs whose geometry variant is not live yet: they read the row's
			// proxy instance (materials_program_pixel.hlsli; Materials_Cutover.md stage 14b).
			if (&binding == BrMaterialProxyProgram()) registry.defines[programIndex].push_back({ L"MATERIALS_PROGRAM_PROXY", L"1" });
		}
		// Forward/AVBOIT (stages 6 and 6c): a blended program without displacement runs its kernel in AVBOIT's pixel shaders, in
		// buckets keyed by its slot and the skinned bit. The defines are the bin's, with the forward host in place of the
		// evaluation entry.
		program->forward.eligible = binding.program->alphaMode == org::materials::graph::AlphaMode::Blend && program->DisplacementCase() == 0u &&
			programIndex + 1u <= kMaterialRasterMaxForwardProgramSlot;
		program->hostEvaluationDebug = binding.hostEvaluationDebug || binding.source.notesDefaults;
		if (program->forward.eligible) {
			for (uint32_t skinned = 0; skinned < 2u; ++skinned) {
				program->forward.buckets[skinned].flags = BrMaterialProgramForwardFlags(binding.program->twoSided, skinned != 0u,
					programIndex + 1u);
			}
			auto defines = ForwardDefinesFromBin(HostProgramBinDefines(program->rt->includePath, binding.source));
			auto& registry = Registry();
			std::scoped_lock lock(registry.mutex);
			if (registry.forwardDefines.size() <= programIndex) registry.forwardDefines.resize(programIndex + 1u);
			registry.forwardDefines[programIndex] = std::move(defines);
		}
		// Programmable coverage (OP6.3b): a masked program whose coverage is class 3 tests it in buckets of its own, keyed by its
		// slot and the skinned bit, in every raster.
		program->coverage.eligible = BrMaterialProgramHasCoverageBuckets(*binding.program) &&
			programIndex + 1u <= kMaterialRasterMaxForwardProgramSlot;
		if (program->coverage.eligible) {
			for (uint32_t skinned = 0; skinned < 2u; ++skinned) {
				program->coverage.buckets[skinned].flags = BrMaterialProgramCoverageFlags(binding.program->twoSided, skinned != 0u,
					programIndex + 1u);
			}
			auto defines = CoverageDefinesFromBin(HostProgramBinDefines(program->rt->includePath, binding.source), *binding.program);
			auto& registry = Registry();
			std::scoped_lock lock(registry.mutex);
			if (registry.coverageDefines.size() <= programIndex) registry.coverageDefines.resize(programIndex + 1u);
			registry.coverageDefines[programIndex] = std::move(defines);
		}
		{
			const org::materials::graph::Program& compiled = *binding.program;
			const auto* covers = compiled.alphaMode != org::materials::graph::AlphaMode::Opaque ? compiled.FindSlice("coverage") : nullptr;
			const auto* displaces = program->DisplacementCase() != 0u ? compiled.FindSlice("displacement") : nullptr;
			for (const auto* slice : { covers, displaces }) {
				if (!slice || !slice->present) continue;
				program->shape.timed |= slice->ReadsTime();
				for (const std::string& name : slice->dynamicValues) {
					if (!name.starts_with("instance.")) program->shape.values.push_back(name);
					else if (slice == covers) program->shape.objectValues.push_back(name);
				}
				if (slice == covers) program->shape.coverage = program->coverage.eligible || slice->ReadsTime() || !slice->dynamicValues.empty();
			}
		}
		m_programs.push_back(std::move(program));
		return programIndex;
	}

	std::string BrMaterialProgramTable::BindRow(const MaterialProgramBinding& binding, uint32_t materialRow, const ::org::materials::ResolveProgramTexture& resolve,
		const org::materials::graph::Instance* proxy) {
		if (!binding.program || !binding.source.ok) return "the program did not compile or generate";
		if (!binding.program->fitted || binding.program->fits.empty()) return "the program has no fit plans (the kernel needs them)";
		std::string error;
		const uint32_t programIndex = EnsureProgram(binding, error);
		if (programIndex == UINT32_MAX) return error;
		// Streams are not the instance's: the host answers each per mesh, the default where a mesh lacks it (OP8.3).
		try {
			if (const auto found = m_rowInstances.find(materialRow); found != m_rowInstances.end() && found->second.program == programIndex) {
				// The runtime refreshes the instance's family data with it.
				m_runtime.ReplaceInstance(found->second.instance, programIndex, binding.instance, resolve);
				++m_rowRepacks[materialRow];
				m_repackedRows.insert(materialRow); // it may close other gates now
				// A row live on a family parent repacks its instance there too (stage 5d).
				if (m_runtime.HasFamilyData(found->second.instance) && !binding.instance.familyBlock.empty()) {
					if (const auto live = m_liveRows.find(materialRow); live != m_liveRows.end()) {
						const uint32_t liveProgram = m_runtime.ProgramOf(live->second);
						if (liveProgram != programIndex && liveProgram != m_proxyProgram)
							m_runtime.ReplaceWithFamilyInstance(live->second, liveProgram, found->second.instance);
					}
				}
				// Its proxy instance too (the path tracer's fallback, stage 9).
				if (proxy && m_proxyProgram != UINT32_MAX) {
					if (const auto proxyRow = m_rowProxies.find(materialRow); proxyRow != m_rowProxies.end()) {
						m_runtime.ReplaceInstance(proxyRow->second, m_proxyProgram, *proxy, resolve);
					}
				}
				m_dirty = true;
				return {};
			}
			const ::org::materials::InstanceHandle instance = AddInstance(programIndex, binding, resolve);
			DropPendingRow(materialRow);
			SetBrMaterialRowStreams(materialRow, binding.source.streams); // the missing-stream report and the stream table (OP8.3)
			// The row's target: its own use, and the pending binding's. The live binding (if any) keeps its instance until the new
			// one goes live.
			if (const auto old = m_rowInstances.find(materialRow); old != m_rowInstances.end()) ReleaseInstanceUse(old->second.instance);
			m_rowInstances[materialRow] = { programIndex, instance };
			AddInstanceUse(instance);
			AddInstanceUse(instance);
			m_pending.push_back({ programIndex, instance, { materialRow } });
			ReportDisplacementTextures(instance);
			// Its family data, for running on a parent (stage 5d), is the instance's: the runtime kept it, the textures resolved now.
			if (IsVoxelGeometryRow(materialRow)) WantVoxelVariant(programIndex);
			// Until it goes live, a row with no live binding renders through the proxy (stage 5c); a live row keeps its program.
			// The row keeps its proxy instance while bound: the path tracer's fallback (stage 9).
			EnsureProxyProgram();
			if (proxy && m_proxyProgram != UINT32_MAX) {
				MaterialProgramBinding proxyBinding = *BrMaterialProxyProgram();
				proxyBinding.instance = *proxy;
				ReleaseRowProxy(materialRow);
				const ::org::materials::InstanceHandle proxyInstance = AddInstance(m_proxyProgram, proxyBinding, resolve);
				AddInstanceUse(proxyInstance);
				m_rowProxies[materialRow] = proxyInstance;
				// A row live on the proxy (its offer's default instance, stage 14b) takes the new instance at once.
				if (const auto live = m_liveRows.find(materialRow); live != m_liveRows.end() && m_runtime.ProgramOf(live->second) == m_proxyProgram)
					MoveLiveRow(materialRow, proxyInstance, m_proxyProgram);
			}
		} catch (const std::exception& e) {
			return e.what();
		}
		m_dirty = true;
		return {};
	}

	::org::materials::InstanceHandle BrMaterialProgramTable::AddInstance(uint32_t programIndex, const MaterialProgramBinding& binding,
		const ::org::materials::ResolveProgramTexture& resolve) {
		return m_runtime.AddInstance(programIndex, binding.instance, resolve);
	}

	void BrMaterialProgramTable::UpdateHostValueRanges() {
		// As PerFrameCB carries them (ResourceManager.cpp) and the program host gives them (materials_program_host.hlsli).
		const auto scale = [](const char* setting) -> org::materials::graph::HostValueRange {
			float value = 1.0f;
			try { value = SettingsManager::GetInstance().cachedSettingValue<float>(setting); }
			catch (...) {} // a process without the renderer's settings (a tool or a test)
			const double s = (std::max)(value, 0.0f);
			return { s, s };
		};
		org::materials::graph::HostValueRanges ranges;
		ranges.emplace(br::materials::kDisplacementScaleInput, scale("objectReyesDisplacementScale"));
		ranges.emplace(br::materials::kTerrainDisplacementScaleInput, scale("terrainReyesDisplacementGlobalScale"));
		if (m_runtime.SetHostValueRanges(std::move(ranges))) m_dirty = true;
	}

	void BrMaterialProgramTable::AddInstanceUse(::org::materials::InstanceHandle instance) {
		if (!m_runtime.Retain(instance))
			spdlog::error("Material programs: a use of instance row {} (generation {}), which was freed (a stale handle)", instance.Row(),
				instance.Generation());
	}

	void BrMaterialProgramTable::ReleaseInstanceUse(::org::materials::InstanceHandle instance) {
		if (m_runtime.Uses(instance) == 0u) {
			spdlog::error("Material programs: instance row {} (generation {}) released more often than used{}", instance.Row(), instance.Generation(),
				m_runtime.IsLive(instance) ? "" : " (a stale handle)");
			return;
		}
		m_runtime.Release(instance);
	}

	void BrMaterialProgramTable::DropPendingRow(uint32_t materialRow) {
		for (auto it = m_pending.begin(); it != m_pending.end();) {
			std::erase(it->materialRows, materialRow);
			if (it->materialRows.empty()) {
				ReleaseInstanceUse(it->instance);
				it = m_pending.erase(it);
			} else {
				++it;
			}
		}
	}

	void BrMaterialProgramTable::EnsureProxyProgram() {
		if (m_proxyTried) return;
		m_proxyTried = true;
		const MaterialProgramBinding* proxy = BrMaterialProxyProgram();
		if (!proxy) return;
		std::string error;
		m_proxyProgram = EnsureProgram(*proxy, error);
		if (m_proxyProgram == UINT32_MAX) {
			spdlog::error("Material programs: the proxy program has no table entry: {}", error);
			return;
		}
		// It never retires, coalesces or parents a family member.
		m_runtime.MarkProxy(m_proxyProgram);
		// Its Reyes patch and voxel variants serve rows on those geometries too.
		for (auto& variant : m_programs[m_proxyProgram]->geometryVariants) variant.wanted = true;
	}

	void BrMaterialProgramTable::ReleaseRowProxy(uint32_t materialRow) {
		if (const auto found = m_rowProxies.find(materialRow); found != m_rowProxies.end()) {
			ReleaseInstanceUse(found->second);
			m_rowProxies.erase(found);
			m_dirty = true;
		}
	}

	void BrMaterialProgramTable::BindRowToProxy(uint32_t materialRow, const org::materials::graph::Instance& proxy, const ::org::materials::ResolveProgramTexture& resolve) {
		EnsureProxyProgram();
		// A row live on the proxy (the default instance it got at its offer) moves to the new instance without a gap.
		const auto live = m_liveRows.find(materialRow);
		const bool liveOnProxy = m_proxyProgram != UINT32_MAX && live != m_liveRows.end() && m_runtime.ProgramOf(live->second) == m_proxyProgram;
		if (liveOnProxy) {
			DropPendingRow(materialRow);
			ReleaseRowProxy(materialRow);
			if (const auto target = m_rowInstances.find(materialRow); target != m_rowInstances.end()) {
				ReleaseInstanceUse(target->second.instance);
				m_rowInstances.erase(target);
			}
		} else {
			UnbindRow(materialRow);
		}
		if (m_proxyProgram == UINT32_MAX) return;
		MaterialProgramBinding proxyBinding = *BrMaterialProxyProgram();
		proxyBinding.instance = proxy;
		const ::org::materials::InstanceHandle proxyInstance = AddInstance(m_proxyProgram, proxyBinding, resolve);
		AddInstanceUse(proxyInstance);
		// Made live by the commit's waiting-row pass once the proxy is published, like a row waiting for its program.
		m_rowProxies[materialRow] = proxyInstance;
		if (liveOnProxy) MoveLiveRow(materialRow, proxyInstance, m_proxyProgram);
		m_dirty = true;
	}

	void BrMaterialProgramTable::SetRowRasterKeys(uint32_t materialRow, std::optional<uint32_t> flags) {
		const auto it = m_rowKeyFlags.find(materialRow);
		if (!flags) {
			if (it == m_rowKeyFlags.end()) return;
			m_rowKeyFlags.erase(it);
		} else {
			if (it != m_rowKeyFlags.end() && it->second == *flags) return;
			m_rowKeyFlags[materialRow] = *flags;
		}
		m_dirty = true;
	}

	void BrMaterialProgramTable::UnbindRow(uint32_t materialRow) {
		m_scriptedRows.erase(materialRow);
		SetRowRasterKeys(materialRow, std::nullopt);
		SetBrMaterialRowStreams(materialRow, {});
		DropPendingRow(materialRow);
		ReleaseRowProxy(materialRow);
		if (const auto target = m_rowInstances.find(materialRow); target != m_rowInstances.end()) {
			ReleaseInstanceUse(target->second.instance);
			m_rowInstances.erase(target);
		}
		if (const auto live = m_liveRows.find(materialRow); live != m_liveRows.end()) {
			ReleaseInstanceUse(live->second);
			m_liveRows.erase(live);
		}
		if (2u * materialRow + 1u < m_bindingWords.size() && m_bindingWords[2u * materialRow] != 0u) {
			m_bindingWords[2u * materialRow] = 0u;
			m_bindingWords[2u * materialRow + 1u] = 0u;
			m_dirty = true;
		}
	}

	void BrMaterialProgramTable::SetRowMaterial(uint32_t materialRow, uint32_t materialID) {
		const auto [row, added] = m_materialRows.try_emplace(materialID, materialRow);
		if (!added && row->second == materialRow) return;
		row->second = materialRow;
		if (m_composeMaterials.contains(materialID)) m_dirty = true;
	}

	void BrMaterialProgramTable::RetireRow(uint32_t materialRow, uint32_t materialID) {
		UnbindRow(materialRow);
		if (m_dynamicValues.erase(materialRow) != 0u) m_dirty = true;
		if (const auto row = m_materialRows.find(materialID); row != m_materialRows.end() && row->second == materialRow) {
			m_materialRows.erase(row);
			if (m_composeMaterials.contains(materialID)) m_dirty = true;
		}
	}

	void BrMaterialProgramTable::SetPaletteDisplacementRow(uint32_t materialRow, PaletteRowScales rowScales) {
		m_paletteDisplacementRows.insert_or_assign(materialRow, std::move(rowScales));
		m_dirty = true;
	}

	void BrMaterialProgramTable::RemovePaletteDisplacementRow(uint32_t materialRow) {
		if (m_paletteDisplacementRows.erase(materialRow) != 0u) m_dirty = true;
	}

	BrMaterialProgramTable::Stats BrMaterialProgramTable::GetStats() const {
		Stats stats;
		const ::org::materials::ProgramRuntimeStats runtime = m_runtime.Stats();
		stats.programs = runtime.programs;
		stats.retiredPrograms = runtime.retiredPrograms;
		stats.coalescedPrograms = runtime.coalescedPrograms;
		stats.instanceRows = runtime.instanceRows;
		stats.freeInstanceRows = runtime.freeInstanceRows;
		for (const auto& program : m_programs) {
			stats.binsHeld += program->bin != UINT32_MAX ? 1u : 0u;
			if (program->bin != UINT32_MAX) stats.binEnd = (std::max)(stats.binEnd, program->bin + 1u);
			for (const auto& variant : program->geometryVariants) {
				if (variant.bin == UINT32_MAX) continue;
				++stats.binsHeld;
				++stats.geometryVariantBins;
				stats.binEnd = (std::max)(stats.binEnd, variant.bin + 1u);
			}
		}
		for (size_t row = 0; 2u * row < m_bindingWords.size(); ++row) {
			stats.liveRows += m_bindingWords[2u * row] != 0u ? 1u : 0u;
		}
		for (const PendingBinding& p : m_pending) stats.pendingRows += static_cast<uint32_t>(p.materialRows.size());
		for (const auto& [row, instance] : m_liveRows) {
			const uint32_t program = m_runtime.ProgramOf(instance);
			if (program == m_proxyProgram) {
				++stats.proxyRows;
			} else if (const auto target = m_rowInstances.find(row); target != m_rowInstances.end() && target->second.program != program) {
				++stats.coalescedRows;
			}
		}
		stats.displacementLiveRows = m_displacementLiveRows;
		stats.displacementDispatch = m_activeDisplacementDispatch;
		for (const auto& program : m_programs) {
			if (program->retired) continue;
			uint32_t live = 0;
			for (const auto& bucket : program->forward.buckets) live += bucket.bucket != UINT32_MAX ? 1u : 0u;
			stats.forwardPrograms += live != 0u ? 1u : 0u;
			stats.forwardBuckets += live;
		}
		stats.forwardLiveRows = m_forwardLiveRows;
		for (const auto& program : m_programs) stats.rayHitPrograms += !program->retired && program->rayHitLive ? 1u : 0u;
		stats.rayHitLiveRows = m_rayHitLiveRows;
		stats.coverageLiveRows = m_coverageLiveRows;
		stats.keyLiveRows = m_keyLiveRows;
		stats.missingStreamPairs = static_cast<uint32_t>(BrMeshStreamsMissingPairs());
		return stats;
	}

	void BrMaterialProgramTable::Commit(const std::function<unsigned(MaterialBinKey)>& acquireSlot,
		const std::function<void(MaterialBinKey)>& releaseSlot, const std::function<bool(MaterialBinKey)>& published,
		const RasterBuckets& buckets) {
		// Programs the runtime retires (no instance for RetireIdleCommits() commits; the proxy never): their bin goes back to the
		// registry and their pipeline is dropped. A later binding of the same program makes a new entry (new index, new key), so no
		// key is ever reused. The proxy's entry is made at the first commit (stage 14b): its pipelines, variants and path tracer
		// closest hit build with the base tables, so no row waits on the fixed path for it, and the path tracer holds its output
		// until it is in.
		EnsureProxyProgram();
		UpdateHostValueRanges();
		m_runtime.FreeReleased(m_publication->CompletedRootRevision());
		for (const uint32_t index : m_runtime.Tick()) {
			auto& program = m_programs[index];
			if (program->bin != UINT32_MAX) {
				releaseSlot(program->key);
				m_dirty = true;
			}
			for (auto& variant : program->geometryVariants) {
				if (variant.bin != UINT32_MAX) {
					releaseSlot(program->key | variant.flag);
					m_dirty = true;
				}
				variant = Program::GeometryVariant{ variant.flag };
			}
			for (const auto& [closed, gate] : program->gateBins) {
				if (gate.bin != UINT32_MAX) {
					releaseSlot(MaterialProgramGateBinKey(program->key, closed));
					m_dirty = true;
				}
			}
			program->gateBins.clear();
			spdlog::info("Material programs: {} retired after {} commits unused; bin {} released", program->rt->name, program->rt->idleCommits,
				program->bin);
			for (const auto& bucket : program->forward.buckets) {
				if (!bucket.acquired) continue;
				buckets.releaseBucket(bucket.flags);
				m_dirty = true;
			}
			program->forward = Program::Forward{};
			for (const auto& bucket : program->coverage.buckets) {
				if (!bucket.acquired) continue;
				buckets.releaseBucket(bucket.flags);
				m_dirty = true;
			}
			program->coverage = Program::Coverage{};
			program->rayHit = {};
			program->rayHitLive = false;
			program->bin = UINT32_MAX;
			program->pipeline = {};
			program->retired = true;
			program->live = false;
		}
		// Programs whose providers' resource sets the attached graph does not declare yet (OP8.2) wait for it.
		for (auto& program : m_programs) {
			if (program->retired) continue;
			const bool held = !BrProviderResourcesLive(program->rt->source.source.resources);
			if (held != program->held) {
				if (held) spdlog::info("Material programs: {} waits for a graph declaring its provider resources", program->rt->name);
				else if (program->requested || program->bin != UINT32_MAX) spdlog::info("Material programs: {} provider resources declared", program->rt->name);
				program->held = held;
				m_dirty = true;
			}
		}
		// New programs: their bins, their records' size, their pipelines.
		for (auto& program : m_programs) {
			if (program->retired || program->held) continue;
			const auto flags = program->key;
			if (program->bin == UINT32_MAX) {
				program->bin = acquireSlot(flags);
				if (program->bin >= m_binRecordWords.size()) m_binRecordWords.resize(program->bin + 1u, 0u);
				m_dirty = true;
			}
			if (!program->requested || !program->pipeline) {
				program->pipeline = RequestBrMaterialEvaluationProgram(flags);
				program->requested = true;
			}
			// The ray hit variant (stage 7), made with the program, not on demand; it runs in the program's bin index.
			if (!program->rayHit)
				program->rayHit = RequestBrMaterialEvaluationProgram(program->key | kMaterialProgramRayHitGeometry);
			if (!program->rayHitLive && program->rayHit.Ready()) {
				program->rayHitLive = true;
				m_dirty = true;
			}
			// Its gate variant bins (D193 (b)): live once published (the pipeline is the program's).
			for (auto& [closed, gate] : program->gateBins) {
				if (gate.live || gate.bin == UINT32_MAX || !published(MaterialProgramGateBinKey(program->key, closed))) continue;
				gate.live = true;
				m_dirty = true;
				spdlog::info("Material programs: {} gate variant {:#x} (closed gates) live in bin {}", program->rt->name, closed, gate.bin);
			}
		}
		// A displacing program's Reyes variant is made when it is bound, not on demand: a displaced material is a Reyes one.
		for (auto& program : m_programs) {
			if (!program->retired && !program->held && program->DisplacementCase() != 0u) program->geometryVariants[0].wanted = true;
		}
		// The dispatch the displacing passes run now: a row's displacement goes live once it has the row's case.
		{
			auto& displacements = ActiveDisplacement();
			std::scoped_lock lock(displacements.mutex);
			const uint64_t active = displacements.active ? displacements.active() : 0u;
			if (active != m_activeDisplacementDispatch) {
				m_activeDisplacementDispatch = active;
				m_dirty = true;
			}
		}
		// Voxel variants of programs bound to rows whose geometry has voxels (rows noted since the last commit; BindRow checks
		// rows noted earlier).
		TakeVoxelGeometryRows();
		// Reyes and voxel variants wanted: their bins and pipelines; live once built and published.
		for (auto& program : m_programs) {
			if (program->retired || program->held) continue;
			for (auto& variant : program->geometryVariants) {
				if (!variant.wanted) continue;
				const auto flags = program->key | variant.flag;
				if (variant.bin == UINT32_MAX) {
					variant.bin = acquireSlot(flags);
					if (variant.bin >= m_binRecordWords.size()) m_binRecordWords.resize(variant.bin + 1u, 0u);
					m_dirty = true;
				}
				if (!variant.pipeline) variant.pipeline = RequestBrMaterialEvaluationProgram(flags);
				if (!variant.live && variant.pipeline.Ready() && published(flags)) {
					variant.live = true;
					m_dirty = true;
					spdlog::info("Material programs: {} {} geometry variant live in bin {}", program->rt->name,
						variant.flag == kMaterialProgramReyesPatchGeometry ? "Reyes patch" : "voxel", variant.bin);
				}
			}
		}
		// Rows waiting for their program, with no live binding: live on a family parent that is live (stage 5d), else on the
		// proxy once it is built and published (stage 5c).
		if (m_proxyProgram != UINT32_MAX && !m_rowProxies.empty()) {
			Program& proxy = *m_programs[m_proxyProgram];
			const bool proxyReady = proxy.pipeline.Ready() && published(proxy.key);
			{
				uint32_t made = 0;
				uint32_t onParents = 0;
				for (const auto& [row, proxyInstance] : m_rowProxies) {
					if (m_liveRows.contains(row)) continue;
					const auto target = m_rowInstances.find(row);
					if (target != m_rowInstances.end() && m_runtime.HasFamilyData(target->second.instance)) {
						const uint32_t parent = m_runtime.FindFamilyParent(target->second.program, [this](uint32_t q) { return ProgramLive(q); });
						if (parent != ::org::materials::kNoProgram) {
							if (const auto instance = m_runtime.AddFamilyInstance(parent, target->second.instance)) {
								MoveLiveRow(row, *instance, parent);
								++onParents;
								continue;
							}
						}
					}
					if (!proxyReady) continue;
					if (2u * row + 1u >= m_bindingWords.size()) m_bindingWords.resize(2u * row + 2u, 0u);
					m_bindingWords[2u * row] = proxyInstance.Row() + 1u;
					m_bindingWords[2u * row + 1u] = proxy.bin;
					AddInstanceUse(proxyInstance);
					m_liveRows[row] = proxyInstance;
					++made;
				}
				if (onParents != 0u) {
					static std::once_flag reported;
					std::call_once(reported, [&] {
						spdlog::info("Material programs: {} waiting rows render through a live family parent", onParents);
					});
				}
				// Also live with no row waiting: rows on programs whose ray hit or geometry variant is not built yet take its bins
				// (Upload; stage 14b).
				if (made != 0u || (proxyReady && !proxy.live)) {
					if (!proxy.live) spdlog::info("Material programs: the proxy program is live in bin {}", proxy.bin);
					proxy.live = true;
					m_dirty = true;
				}
			}
		}
		// Bindings whose program is built and whose bin the published state lists.
		// A row whose own program is the proxy's (its generated source is the proxy's, as a blended untextured surface's is
		// under the path tracer: D186) goes live on it like any other; it used to wait for ever.
		for (auto it = m_pending.begin(); it != m_pending.end();) {
			Program& program = *m_programs[it->program];
			if (program.held || !program.pipeline.Ready() || !published(program.key)) {
				++it;
				continue;
			}
			// D193 (b): an instance that closes gates lists under the program's gate variant bin for them, acquired here and live
			// once published; the binding waits for it.
			const uint32_t bin = LiveBinFor(program, m_runtime.ClosedGates(it->instance), acquireSlot, published);
			if (bin == UINT32_MAX) {
				++it;
				continue;
			}
			for (const uint32_t row : it->materialRows) {
				if (2u * row + 1u >= m_bindingWords.size()) m_bindingWords.resize(2u * row + 2u, 0u);
				m_bindingWords[2u * row] = it->instance.Row() + 1u;
				m_bindingWords[2u * row + 1u] = bin;
				// The row's live binding holds a use; the one it replaces gives its use back.
				AddInstanceUse(it->instance);
				if (const auto live = m_liveRows.find(row); live != m_liveRows.end()) ReleaseInstanceUse(live->second);
				m_liveRows[row] = it->instance;
			}
			if (!program.live) spdlog::info("Material programs: {} live in bin {}", program.rt->name, program.bin);
			m_programs[it->program]->live = true;
			// Its streamed textures hold their bootstrap mip until a footprint reaches streaming: readiness waits for it.
			m_footprintFeedback.NoteLive(it->instance.Row(), m_runtime);
			ReportDisplacementTextures(it->instance);
			ReleaseInstanceUse(it->instance); // the pending binding's
			it = m_pending.erase(it);
			m_dirty = true;
		}
		RebinRepackedRows(acquireSlot, published);
		// Coalescing (stage 5d): the last pixel counts read back, and the rows of coalesced programs moved to their parents.
		Coalesce();
		// Forward/AVBOIT (stage 6): blended programs' buckets.
		CommitForwardBuckets(buckets);
		// Programmable coverage (OP6.3b): masked programs' coverage buckets.
		CommitCoverageBuckets(buckets);
		// Program keys (OP6.5): rows whose program's raster flags differ from their material's.
		CommitKeyBuckets(buckets);
		// The specular IBL's class 5 draw and stochastic's wide class run only while pixels for them can exist.
		g_storedClosures.store(m_runtime.MaxStoredClosures([this](uint32_t q) { return ProgramLive(q); }), std::memory_order_release);
		PublishPathTracePrograms();
		// Meshes registering named attribute sets a bound program reads (BrMeshStreams.h) repost the stream table.
		if (BrMeshStreamsRevision() != m_meshStreamsRevision) m_dirty = true;
		{
			const Stats stats = GetStats();
			std::scoped_lock lock(g_lastStatsMutex);
			g_lastStats = stats;
		}
		Upload();

		// The pool: grown to the demand of the last frame read back (the module's policy: ORGMaterials/ProgramFeedback.h).
		if (const auto step = m_recordPoolGrowth.Commit(m_module->RecordPoolWords()); step.implausible) {
			spdlog::error("Material programs: record cursor read back {} words (0x{:x}), more than any frame asks for; the pool "
				"is not grown", step.demand, step.demand);
		} else if (step.growTo != 0u) {
			// A new version: frames bind it once it is published (the records are rewritten every frame, so nothing is copied).
			m_module->GrowRecordPool(step.growTo);
			spdlog::info("Material programs: record pool grown to {} words ({:.2f} MB) for a demand of {} words", step.growTo,
				step.growTo * 4.0 / (1024.0 * 1024.0), step.demand);
		}
		// One readback at a time, every 8 commits; one not answered in 16 is asked again (see the footprints below).
		m_recordPoolGrowth.Tick(ReadbackRequest(m_module->ProgramResolver(::org::materials::ProgramBuffer::RecordCursor)));

		// Coalescing (stage 5d): the next pixel count readback is 8 commits on.
		++m_commitsSincePixelReadback;
		if (m_commitsSincePixelReadback >= 16u) m_pixelReadback->inFlight.store(false, std::memory_order_release);
		if (m_commitsSincePixelReadback >= 8u) RequestPixelCountReadback();

		// Footprint feedback: what the last readback found goes to the sink; the next readback is 8 commits on. The readback sets
		// the words back to empty in the submission that copies them, so the next one holds only what was evaluated after it, and
		// the reset posts no version: a new version changes the frames' binding and re-records kept batches (OP6b.2c2). One not
		// answered in 16 commits is asked again (an answer normally takes 3 or 4): the first request after a graph rebuild can
		// wait seconds for its answer, and new rows' textures stay at their bootstrap mip until one comes. A late answer is
		// still used.
		m_footprintFeedback.Take(m_runtime, m_footprintSink);
		m_footprintFeedback.Tick(m_footprintSink ? ReadbackRequest(m_module->ProgramResolver(::org::materials::ProgramBuffer::Footprints), org::materials::graph::kFootprintNone)
												 : ::org::materials::WordsReadback::Request{});
	}

	void BrMaterialProgramTable::ReportDisplacementTextures(::org::materials::InstanceHandle instance) {
		// The dicer evaluates displacement at points with zero gradients (clodProgramDisplacement.hlsli), so it reads the top mip of
		// the height's resident window. Until a footprint arrives that window is the bootstrap mip, and the surface dices flat.
		// The program's displacement slice's textures are asked for at their finest now. The readback's
		// footprints take over at the next policy ticks, and the window comes down to the screen's demand after streaming's
		// downgrade wait.
		if (!m_footprintSink) return;
		if (const auto reports = m_runtime.DisplacementTextures(instance); !reports.empty()) m_footprintSink(reports);
	}

	::org::materials::WordsReadback::Request BrMaterialProgramTable::ReadbackRequest(const std::shared_ptr<org::IResourceResolver>& resolver,
		std::optional<uint32_t> fillAfter) const {
		return [resolver, fillAfter](::org::materials::WordsReadback::Answer answer) {
			auto* service = br::GetReadbackCaptureService();
			if (!service || !resolver) return false;
			// The newest published version, which frames bind from their next acceptance on. A readback that straddles a new
			// version reads the old one, whose words are still valid (a footprint is a minimum, the cursor a demand).
			const auto resolved = resolver->Resolve();
			if (resolved.empty() || !resolved.front()) return false;
			std::shared_ptr<org::Resource> resource = resolved.front();
			org::Resource* raw = resource.get();
			auto callback = [answer = std::move(answer), resource = std::move(resource)](ReadbackCaptureResult&& result) {
				answer(ReadbackWords(result));
			};
			if (fillAfter) service->RequestReadbackAndFillAfterGraph(raw, *fillAfter, std::move(callback));
			else service->RequestReadbackCaptureAfterGraph(raw, {}, std::move(callback));
			return true;
		};
	}

	void BrMaterialProgramTable::PostFootprints() {
		m_module->PostFootprints(m_footprintFeedback.Words(), org::materials::graph::kFootprintNone);
	}

	void BrMaterialProgramTable::CommitForwardBuckets(const RasterBuckets& buckets) {
		// The published buckets' flags, for the remap's skinned key (clodHostMaterial.hlsli).
		if (!std::ranges::equal(buckets.publishedBuckets, m_publishedBucketFlags)) {
			m_publishedBucketFlags.assign(buckets.publishedBuckets.begin(), buckets.publishedBuckets.end());
			// A skinned key is acquired once skinned geometry has a bucket of its own, and kept until its program retires.
			m_skinnedGeometry = m_skinnedGeometry || std::ranges::any_of(m_publishedBucketFlags, [](uint32_t flags) {
				return (flags & MaterialRasterFlagsSkinned) != 0u && GetForwardProgram(static_cast<MaterialRasterFlags>(flags)) == 0u;
			});
			m_dirty = true;
		}
		const uint32_t shadingFlags = g_forwardShadingFlags.load(std::memory_order_acquire);
		const auto sets = BrSwitchableHostPipelineFlagSets();
		for (auto& program : m_programs) {
			if (program->retired || program->held || !program->forward.eligible) continue;
			for (uint32_t key = 0; key < program->forward.buckets.size(); ++key) {
				auto& forward = program->forward.buckets[key];
				// The bucket at the program's first commit (the skinned one once skinned geometry is drawn), so its pipelines build
				// while the program's bin does.
				if (!forward.acquired) {
					if (key == 1u && !m_skinnedGeometry) continue;
					buckets.acquireBucket(forward.flags);
					forward.acquired = true;
				}
				if (!forward.occupancy) forward.occupancy = org::clod::CLodRequestHardwareRasterPipeline(org::clod::CLodRasterOutputKind::AVBOITOccupancy, forward.flags, false, false);
				if (!forward.capture) forward.capture = org::clod::CLodRequestHardwareRasterPipeline(org::clod::CLodRasterOutputKind::AVBOIT, forward.flags, false, false);
				// Every flag set's shading pipeline at once (the preprocess compiled them all), so a settings change finds its pipeline
				// built and the bucket stays on the program.
				size_t current = sets.size();
				for (size_t set = 0; set < sets.size(); ++set) {
					if (!forward.shading[set]) {
						forward.shading[set] = org::clod::CLodRequestHardwareRasterPipeline(org::clod::CLodRasterOutputKind::AVBOITShading, forward.flags, false, false, sets[set]);
					}
					if (!forward.deepVisibility[set]) {
						forward.deepVisibility[set] = org::clod::CLodRequestHardwareRasterPipeline(org::clod::CLodRasterOutputKind::DeepVisibility, forward.flags, false, false, sets[set]);
					}
					if (sets[set] == shadingFlags) current = set;
				}
				uint32_t published = UINT32_MAX;
				if (const auto found = std::ranges::find(m_publishedBucketFlags, forward.flags); found != m_publishedBucketFlags.end())
					published = static_cast<uint32_t>(found - m_publishedBucketFlags.begin());
				if (published != forward.published) {
					forward.published = published;
					m_dirty = true;
				}
				uint32_t bucket = UINT32_MAX;
				if (forward.occupancy.Ready() && forward.capture.Ready() && current < sets.size() && forward.shading[current].Ready()
					&& forward.deepVisibility[current].Ready())
					bucket = published;
				if (bucket != forward.bucket) {
					if (bucket != UINT32_MAX && forward.bucket == UINT32_MAX)
						spdlog::info("Material programs: {} draws forward in raster bucket {}{}", program->rt->name, bucket, key == 1u ? " (skinned)" : "");
					forward.bucket = bucket;
					m_dirty = true;
				}
			}
		}
	}

	void BrMaterialProgramTable::CommitCoverageBuckets(const RasterBuckets& buckets) {
		// CommitForwardBuckets kept the published flags and the skinned key.
		for (auto& program : m_programs) {
			if (program->retired || program->held || !program->coverage.eligible) continue;
			for (uint32_t key = 0; key < program->coverage.buckets.size(); ++key) {
				auto& coverage = program->coverage.buckets[key];
				// At the program's first commit (the skinned one once skinned geometry is drawn), with every raster's pipeline, so
				// they build while the program's bin does and no raster meets the bucket without its pipeline.
				if (!coverage.acquired) {
					if (key == 1u && !m_skinnedGeometry) continue;
					buckets.acquireBucket(coverage.flags);
					coverage.acquired = true;
				}
				for (uint32_t singleView = 0; singleView < 2u; ++singleView) {
					if (!coverage.visibility[singleView]) {
						coverage.visibility[singleView] = org::clod::CLodRequestHardwareRasterPipeline(org::clod::CLodRasterOutputKind::VisibilityBuffer,
							coverage.flags, false, singleView != 0u);
					}
				}
				if (!coverage.shadow) coverage.shadow = org::clod::CLodRequestHardwareRasterPipeline(org::clod::CLodRasterOutputKind::VirtualShadow, coverage.flags, false, false);
				if (!coverage.software) coverage.software = org::clod::CLodRequestSoftwareRasterPipeline(coverage.flags, org::clod::CLodRasterOutputKind::VisibilityBuffer);
				if (!coverage.softwareShadow) coverage.softwareShadow = org::clod::CLodRequestSoftwareRasterPipeline(coverage.flags, org::clod::CLodRasterOutputKind::VirtualShadow);
				uint32_t published = UINT32_MAX;
				if (const auto found = std::ranges::find(m_publishedBucketFlags, coverage.flags); found != m_publishedBucketFlags.end())
					published = static_cast<uint32_t>(found - m_publishedBucketFlags.begin());
				if (published != coverage.published) {
					coverage.published = published;
					m_dirty = true;
				}
				const uint32_t bucket = coverage.Ready() ? published : UINT32_MAX;
				if (bucket != coverage.bucket) {
					if (bucket != UINT32_MAX && coverage.bucket == UINT32_MAX)
						spdlog::info("Material programs: {} tests its coverage in raster bucket {}{}", program->rt->name, bucket,
							key == 1u ? " (skinned)" : "");
					coverage.bucket = bucket;
					m_dirty = true;
				}
			}
		}
	}

	void BrMaterialProgramTable::CommitKeyBuckets(const RasterBuckets& buckets) {
		// The keys rows name, each with its skinned key once skinned geometry is drawn (CommitForwardBuckets kept that).
		std::vector<uint32_t> wanted;
		for (const auto& [row, flags] : m_rowKeyFlags) {
			wanted.push_back(flags);
			if (m_skinnedGeometry) wanted.push_back(flags | MaterialRasterFlagsSkinned);
		}
		std::ranges::sort(wanted);
		wanted.erase(std::unique(wanted.begin(), wanted.end()), wanted.end());
		// A key no row names any more gives its bucket back.
		for (auto it = m_keyBuckets.begin(); it != m_keyBuckets.end();) {
			if (std::ranges::binary_search(wanted, it->first)) {
				++it;
				continue;
			}
			if (it->second.acquired) buckets.releaseBucket(it->first);
			it = m_keyBuckets.erase(it);
			m_dirty = true;
		}
		for (const uint32_t flags : wanted) {
			KeyBucket& key = m_keyBuckets[flags];
			// Acquired with every raster's pipeline, so no raster meets the bucket without its pipeline (the bucket's flags are a
			// material's, so these are the pipelines its materials draw with).
			if (!key.acquired) {
				buckets.acquireBucket(flags);
				key.acquired = true;
			}
			for (uint32_t singleView = 0; singleView < 2u; ++singleView) {
				if (!key.visibility[singleView])
					key.visibility[singleView] = org::clod::CLodRequestHardwareRasterPipeline(org::clod::CLodRasterOutputKind::VisibilityBuffer, flags, false, singleView != 0u);
			}
			if (!key.shadow) key.shadow = org::clod::CLodRequestHardwareRasterPipeline(org::clod::CLodRasterOutputKind::VirtualShadow, flags, false, false);
			if (!key.software) key.software = org::clod::CLodRequestSoftwareRasterPipeline(flags, org::clod::CLodRasterOutputKind::VisibilityBuffer);
			if (!key.softwareShadow) key.softwareShadow = org::clod::CLodRequestSoftwareRasterPipeline(flags, org::clod::CLodRasterOutputKind::VirtualShadow);
			uint32_t bucket = UINT32_MAX;
			if (key.Ready()) {
				if (const auto found = std::ranges::find(m_publishedBucketFlags, flags); found != m_publishedBucketFlags.end())
					bucket = static_cast<uint32_t>(found - m_publishedBucketFlags.begin());
			}
			if (bucket != key.bucket) {
				if (bucket != UINT32_MAX && key.bucket == UINT32_MAX)
					spdlog::info("Material programs: the program key 0x{:x} draws in raster bucket {}", flags, bucket);
				key.bucket = bucket;
				m_dirty = true;
			}
		}
	}

	void BrMaterialProgramTable::TakeVoxelGeometryRows() {
		std::vector<uint32_t> rows;
		{
			auto& voxels = VoxelRows();
			std::scoped_lock lock(voxels.mutex);
			rows.swap(voxels.fresh);
		}
		for (const uint32_t row : rows) {
			if (const auto target = m_rowInstances.find(row); target != m_rowInstances.end()) WantVoxelVariant(target->second.program);
		}
	}

	void BrMaterialProgramTable::WantVoxelVariant(uint32_t programIndex) {
		if (programIndex >= m_programs.size() || m_programs[programIndex]->retired) return;
		m_programs[programIndex]->geometryVariants[1].wanted = true;
	}

	bool BrMaterialProgramTable::ProgramLive(uint32_t programIndex) const { return programIndex < m_programs.size() && m_programs[programIndex]->live; }

	bool BrMaterialProgramTable::CoversVariants(uint32_t parent, uint32_t child) const {
		const Program& p = *m_programs[parent];
		const Program& c = *m_programs[child];
		for (size_t v = 0; v < c.geometryVariants.size(); ++v) {
			if (c.geometryVariants[v].live && !p.geometryVariants[v].live) return false;
		}
		return true;
	}

	uint32_t BrMaterialProgramTable::LiveBinFor(Program& program, uint32_t closed, const std::function<unsigned(MaterialBinKey)>& acquireSlot,
		const std::function<bool(MaterialBinKey)>& published) {
		if (closed == 0u) return program.bin;
		Program::GateBin& gate = program.gateBins[closed];
		const MaterialBinKey gateKey = MaterialProgramGateBinKey(program.key, closed);
		if (gate.bin == UINT32_MAX) {
			gate.bin = acquireSlot(gateKey);
			if (gate.bin >= m_binRecordWords.size()) m_binRecordWords.resize(gate.bin + 1u, 0u);
			m_dirty = true;
		}
		if (!gate.live && published(gateKey)) {
			gate.live = true;
			spdlog::info("Material programs: {} gate variant {:#x} (closed gates) live in bin {}", program.rt->name, closed, gate.bin);
		}
		return gate.live ? gate.bin : UINT32_MAX;
	}

	void BrMaterialProgramTable::RebinRepackedRows(const std::function<unsigned(MaterialBinKey)>& acquireSlot,
		const std::function<bool(MaterialBinKey)>& published) {
		for (auto it = m_repackedRows.begin(); it != m_repackedRows.end();) {
			const uint32_t row = *it;
			const auto live = m_liveRows.find(row);
			const uint32_t index = live != m_liveRows.end() ? m_runtime.ProgramOf(live->second) : ::org::materials::kNoProgram;
			// A row that is not live, or live on the proxy, takes its bin when its binding goes live.
			if (index >= m_programs.size() || index == m_proxyProgram) {
				it = m_repackedRows.erase(it);
				continue;
			}
			Program& program = *m_programs[index];
			const uint32_t closed = m_runtime.ClosedGates(live->second);
			// On a family parent it takes a gate bin the parent already has, as MoveLiveRow: coalescing is there to save bins.
			const auto target = m_rowInstances.find(row);
			const bool own = target != m_rowInstances.end() && target->second.program == index;
			const uint32_t bin = own ? LiveBinFor(program, closed, acquireSlot, published) : program.BinFor(closed);
			if (bin == UINT32_MAX) {
				++it; // stays in its bin, which runs the same program, until the gate bin is published
				continue;
			}
			if (m_bindingWords[2u * row + 1u] != bin) {
				m_bindingWords[2u * row + 1u] = bin;
				m_dirty = true;
			}
			it = m_repackedRows.erase(it);
		}
	}

	void BrMaterialProgramTable::MoveLiveRow(uint32_t materialRow, ::org::materials::InstanceHandle instance, uint32_t program) {
		if (2u * materialRow + 1u >= m_bindingWords.size()) m_bindingWords.resize(2u * materialRow + 2u, 0u);
		m_bindingWords[2u * materialRow] = instance.Row() + 1u;
		m_bindingWords[2u * materialRow + 1u] = m_programs[program]->BinFor(m_runtime.ClosedGates(instance));
		AddInstanceUse(instance);
		if (const auto live = m_liveRows.find(materialRow); live != m_liveRows.end()) ReleaseInstanceUse(live->second);
		m_liveRows[materialRow] = instance;
		m_dirty = true;
	}

	void BrMaterialProgramTable::RequestPixelCountReadback() {
		auto* service = br::GetReadbackCaptureService();
		if (!service || !m_pixelCounts) return;
		if (m_pixelReadback->inFlight.exchange(true)) return;
		m_commitsSincePixelReadback = 0;
		// The newest published version: a readback that straddles a new version reads the old one, whose counts are still per bin.
		const auto resolved = m_pixelCounts->Resolve();
		if (resolved.empty() || !resolved.front()) {
			m_pixelReadback->inFlight.store(false, std::memory_order_release);
			return;
		}
		const auto capture = [](std::shared_ptr<WordsReadback> readback) {
			return [readback = std::move(readback)](ReadbackCaptureResult&& result) {
				{
					std::scoped_lock lock(readback->mutex);
					readback->words.resize(result.data.size() / sizeof(uint32_t));
					if (!readback->words.empty()) std::memcpy(readback->words.data(), result.data.data(), readback->words.size() * sizeof(uint32_t));
					readback->fresh = true;
				}
				readback->inFlight.store(false, std::memory_order_release);
			};
		};
		service->RequestReadbackCaptureAfterGraph(resolved.front().get(), {}, capture(m_pixelReadback));
		// The hit classification's counts with them; a graph without ray traced reflections leaves them zero.
		if (m_hitCounts && !m_hitReadback->inFlight.exchange(true)) {
			const auto hits = m_hitCounts->Resolve();
			if (!hits.empty() && hits.front()) service->RequestReadbackCaptureAfterGraph(hits.front().get(), {}, capture(m_hitReadback));
			else m_hitReadback->inFlight.store(false, std::memory_order_release);
		}
	}

	void BrMaterialProgramTable::LogHitCounts() {
		std::vector<uint32_t> counts;
		{
			std::scoped_lock lock(m_hitReadback->mutex);
			if (!m_hitReadback->fresh) return;
			m_hitReadback->fresh = false;
			counts.swap(m_hitReadback->words);
		}
		uint32_t bins = 0;
		uint64_t hits = 0;
		for (const uint32_t count : counts) {
			bins += count != 0u ? 1u : 0u;
			hits += count;
		}
		// Logged when the bins change or the total moves by more than 1% (a static view's hits settle as the RVT's pages do).
		const auto [loggedBins, loggedHits] = m_loggedHits;
		const uint64_t moved = hits > loggedHits ? hits - loggedHits : loggedHits - hits;
		if (bins == loggedBins && moved * 100u <= loggedHits) return;
		m_loggedHits = { bins, hits };
		spdlog::info("Material programs: reflection hits: {} bins with hits, {} hits", bins, hits);
	}

	namespace {
		// The last per-bin pixel counts read back, for BR_TEST_SKIP_EMPTY_BINS (BrMaterialBinWasEmpty).
		std::mutex g_lastPixelCountsMutex;
		std::vector<uint32_t> g_lastPixelCounts;
	} // namespace

	bool BrMaterialBinWasEmpty(uint32_t bin) {
		std::scoped_lock lock(g_lastPixelCountsMutex);
		return bin < g_lastPixelCounts.size() && g_lastPixelCounts[bin] == 0u;
	}

	namespace {
		// Coalescing's pixel threshold (Materials_Overhaul_Census.md: 8,192, about 0.4% of 1080p).
		constexpr uint32_t kDefaultCoalescePixels = 8192u;
		// The threshold, or BR_MATERIAL_COALESCE_PIXELS; 0 turns coalescing off.
		uint32_t CoalescePixels() {
			static const uint32_t pixels = static_cast<uint32_t>(ReadEnvironmentUnsigned("BR_MATERIAL_COALESCE_PIXELS").value_or(kDefaultCoalescePixels));
			return pixels;
		}
	} // namespace

	void BrMaterialProgramTable::Coalesce() {
		LogHitCounts();
		std::vector<uint32_t> counts;
		{
			std::scoped_lock lock(m_pixelReadback->mutex);
			if (!m_pixelReadback->fresh) return;
			m_pixelReadback->fresh = false;
			counts.swap(m_pixelReadback->words);
		}
		{
			std::scoped_lock lock(g_lastPixelCountsMutex);
			g_lastPixelCounts = counts;
		}
		const auto pixelsOf = [&](uint32_t bin) { return bin < counts.size() ? counts[bin] : 0u; };
		// A program's pixels: its bin's and its geometry variants'.
		uint32_t programBinsWithPixels = 0;
		std::vector<uint32_t> programPixels(m_programs.size(), 0u);
		for (uint32_t p = 0; p < m_programs.size(); ++p) {
			const Program& program = *m_programs[p];
			if (program.retired) continue;
			programPixels[p] = pixelsOf(program.bin);
			programBinsWithPixels += programPixels[p] != 0u ? 1u : 0u;
			for (const auto& [closed, gate] : program.gateBins) {
				const uint32_t pixels = gate.bin != UINT32_MAX ? pixelsOf(gate.bin) : 0u;
				programPixels[p] += pixels;
				programBinsWithPixels += pixels != 0u ? 1u : 0u;
			}
			for (const auto& variant : program.geometryVariants) {
				const uint32_t pixels = pixelsOf(variant.bin);
				programPixels[p] += variant.bin != UINT32_MAX ? pixels : 0u;
				programBinsWithPixels += variant.bin != UINT32_MAX && pixels != 0u ? 1u : 0u;
			}
		}
		// The runtime decides (ProgramRuntime::Coalesce); here a parent must have its geometry variants live where the child's are.
		const auto made = m_runtime.Coalesce(programPixels, { .pixels = CoalescePixels() },
			[this](uint32_t q) { return ProgramLive(q); }, [this](uint32_t parent, uint32_t child) { return CoversVariants(parent, child); });
		for (const auto& c : made) {
			spdlog::info("Material programs: {} ({} pixels) coalesced into {} ({} pixels)", m_programs[c.program]->rt->name, c.pixels,
				m_programs[c.parent]->rt->name, c.parentPixels);
		}
		// The live rows of coalesced programs move to their parents, each on an instance from its target's family data.
		std::vector<uint32_t> rows;
		for (const auto& [row, instance] : m_liveRows) {
			const uint32_t program = m_runtime.ProgramOf(instance);
			if (program < m_programs.size() && m_programs[program]->rt->coalescedInto != ::org::materials::kNoProgram) rows.push_back(row);
		}
		uint32_t moved = 0;
		for (const uint32_t row : rows) {
			const uint32_t program = m_runtime.ProgramOf(m_liveRows[row]);
			const auto target = m_rowInstances.find(row);
			if (target == m_rowInstances.end() || target->second.program != program) continue;
			const uint32_t parent = m_programs[program]->rt->coalescedInto;
			const auto instance = m_runtime.AddFamilyInstance(parent, target->second.instance);
			if (!instance) continue;
			MoveLiveRow(row, *instance, parent);
			++moved;
		}
		// What the bins hold: bins with pixels, program bins among them, near-empty ones; logged on change.
		uint32_t binsWithPixels = 0;
		uint32_t nearEmpty = 0;
		for (const uint32_t pixels : counts) {
			binsWithPixels += pixels != 0u ? 1u : 0u;
			nearEmpty += pixels != 0u && pixels < 64u ? 1u : 0u;
		}
		const uint32_t coalesced = m_runtime.Stats().coalescedPrograms;
		const std::array<uint32_t, 4> key{ binsWithPixels, programBinsWithPixels, nearEmpty, coalesced };
		if (key != m_loggedPixelKey || moved != 0u) {
			m_loggedPixelKey = key;
			spdlog::info("Material programs: {} bins with pixels ({} program bins, {} under 64 pixels); {} programs coalesced, {} rows moved "
				"to a parent", binsWithPixels, programBinsWithPixels, nearEmpty, coalesced, moved);
			// The family members, for the bin count before and after coalescing.
			for (uint32_t p = 0; p < m_programs.size(); ++p) {
				const Program& program = *m_programs[p];
				if (program.retired || !program.live || p == m_proxyProgram) continue;
				const auto& family = program.rt->source.program->family;
				spdlog::info("Material programs:   {} family {:016x} mask {:03x} pixels {}{}", program.rt->name, program.rt->InFamily() ? family.id : 0u,
					program.rt->InFamily() ? family.presentMask : 0u, program.rt->pixels,
					program.rt->coalescedInto != ::org::materials::kNoProgram ? " -> " + m_programs[program.rt->coalescedInto]->rt->name : std::string());
			}
		}
	}

	void BrMaterialProgramTable::PublishPathTracePrograms() {
		std::vector<uint32_t> key;
		for (uint32_t index = 0; index < m_programs.size(); ++index) {
			if (!m_programs[index]->retired && !m_programs[index]->held) key.push_back(index);
		}
		if (key == m_pathTraceProgramKey) return;
		m_pathTraceProgramKey = key;
		auto set = std::make_shared<BrMaterialPathTracePrograms>();
		for (const uint32_t index : key) {
			BrMaterialPathTraceProgram program;
			program.index = index;
			program.defines = BrMaterialProgramDefines(m_programs[index]->key);
			program.proxy = index == m_proxyProgram;
			program.transmits = m_programs[index]->rt && m_programs[index]->rt->source.source.transmits;
			set->transmits = set->transmits || (program.transmits && !program.proxy && !program.defines.empty());
			if (!program.defines.empty()) set->programs.push_back(std::move(program));
		}
		std::scoped_lock lock(g_pathTraceProgramsMutex);
		set->revision = g_pathTracePrograms->revision + 1u;
		g_pathTracePrograms = std::move(set);
	}

	void BrMaterialProgramTable::Upload() {
		if (!m_dirty) {
			// The newest root's row records name none of the rows released since the last post.
			m_runtime.StampReleased(m_publication->PostedRootRevision());
			return;
		}
		m_dirty = false;
		// Every image of the group is built and posted (BrMaterialPrograms.h): the service keeps the versions whose bytes did not
		// change.
		const uint32_t rows = static_cast<uint32_t>(m_bindingWords.size() / 2u);
		std::vector<BindingEntry> entries(std::max<size_t>(rows, 1024u));
		std::vector<DisplacementEntry> displacement(entries.size());
		std::vector<ForwardBucketEntry> forwardBuckets(entries.size());
		std::vector<CoverageEntry> coverageEntries(entries.size());
		std::vector<uint32_t> rayHitBins(entries.size(), UINT32_MAX);
		// D193 (b): per row, the gates its instance closes (the path tracer's reorder hint reads them from the row record); per bin,
		// whether its rows close different gates (a bin mixing the generated code's paths; 0 by construction).
		std::vector<uint32_t> closedGates(entries.size(), 0u);
		std::unordered_map<uint32_t, uint32_t> binGates;
		std::set<uint32_t> mixedBins;
		std::unordered_map<uint32_t, RowShape> shapes;
		{
			uint32_t forwardLive = 0;
			uint32_t coverageLive = 0;
			uint32_t rayHitLive = 0;
			// The cases of the dispatch the displacing passes run (stage 4c2).
			std::vector<uint32_t> activeCases;
			{
				if (const auto dispatch = BrMaterialProgramSources().DisplacementDispatchById(m_activeDisplacementDispatch)) activeCases = dispatch->cases;
			}
			// Held (stage 14b): a blended row whose program's forward bucket is not live for it yet (the row waits for the program,
			// or the bucket's pipelines build) does not draw. Its entry names the bucket once published, with kForwardBucketHeld:
			// the raster passes skip the bucket until its pipelines are built, and the bucket's kernel discards held rows
			// (clodHostProgramSurface.hlsli). Before the bucket is published the entry is kForwardBucketHeld alone: the clusters
			// stay in their fixed bucket, whose resolve discards them (clodHostResolve.hlsli). Before, these clusters drew through
			// the fixed forward path.
			uint32_t forwardHeld = 0;
			const auto holdForward = [&](uint32_t row, uint32_t programIndex) {
				const auto& buckets = m_programs[programIndex]->forward.buckets;
				ForwardBucketEntry& entry = forwardBuckets[row];
				bool held = false;
				for (uint32_t key = 0; key < 2u; ++key) {
					uint32_t& word = key == 0u ? entry.unskinned : entry.skinned;
					if (word != 0u) continue;
					word = (buckets[key].published == UINT32_MAX ? 0u : buckets[key].published + 1u) | kForwardBucketHeld;
					held = true;
				}
				forwardHeld += held ? 1u : 0u;
			};
			const auto& instanceRows = m_runtime.Instances().Rows();
			const auto* proxyVariants = m_proxyProgram < m_programs.size() ? &m_programs[m_proxyProgram]->geometryVariants : nullptr;
			const bool proxyRayHit = m_proxyProgram < m_programs.size() && m_programs[m_proxyProgram]->rayHitLive
				&& m_programs[m_proxyProgram]->live;
			uint32_t displacementLive = 0;
			for (uint32_t row = 0; row < rows; ++row) {
				BindingEntry& entry = entries[row];
				entry.instance = m_bindingWords[2u * row];
				entry.bin = m_bindingWords[2u * row + 1u];
				if (entry.instance == 0u || entry.instance - 1u >= instanceRows.size()) continue;
				const uint32_t programIndex = instanceRows[entry.instance - 1u].program;
				if (programIndex >= m_programs.size()) continue;
				closedGates[row] = m_runtime.ClosedGates(entry.instance - 1u);
				if (const auto [bin, added] = binGates.try_emplace(entry.bin, closedGates[row]); !added && bin->second != closedGates[row]) mixedBins.insert(entry.bin);
				// Its reflection hits evaluate through the program once its ray hit variant is built (stage 7), in the bin its pixels
				// use.
				if (m_programs[programIndex]->rayHitLive) {
					rayHitBins[row] = entry.bin;
					++rayHitLive;
				} else if (proxyRayHit && m_rowProxies.contains(row)) {
					// Until then, through the proxy's ray hit variant, whose bin reads the row's proxy instance (stage 14b).
					rayHitBins[row] = m_programs[m_proxyProgram]->bin;
				}
				// Its clusters draw in its program's forward bucket for their geometry key while that is live (stages 6 and 6c): the
				// row's binding names an instance of the program, so the bucket's kernel reads the row's instance.
				const auto& forward = m_programs[programIndex]->forward.buckets;
				if (forward[0].bucket != UINT32_MAX) forwardBuckets[row].unskinned = forward[0].bucket + 1u;
				if (forward[1].bucket != UINT32_MAX) forwardBuckets[row].skinned = forward[1].bucket + 1u;
				forwardLive += forwardBuckets[row].unskinned != 0u || forwardBuckets[row].skinned != 0u ? 1u : 0u;
				if (m_programs[programIndex]->forward.eligible) holdForward(row, programIndex);
				// A programmable coverage's rows draw in its coverage bucket for their geometry key while that is live (OP6.3b).
				const auto& coverage = m_programs[programIndex]->coverage.buckets;
				if (coverage[0].bucket != UINT32_MAX) forwardBuckets[row].unskinned = coverage[0].bucket + 1u;
				if (coverage[1].bucket != UINT32_MAX) forwardBuckets[row].skinned = coverage[1].bucket + 1u;
				coverageLive += coverage[0].bucket != UINT32_MAX || coverage[1].bucket != UINT32_MAX ? 1u : 0u;
				// Its coverage case for the passes that test it in ray queries (OP6.3c): a pass whose dispatch lacks the case tests
				// the row's coverage row instead (clodHostRayMaterial.hlsli).
				if (const uint32_t coverageCase = m_programs[programIndex]->CoverageCase(); coverageCase != 0u) {
					coverageEntries[row] = { coverageCase, BrCoverageRasterSampleRequirements(*m_programs[programIndex]->rt->source.program) };
				}
				const auto& variants = m_programs[programIndex]->geometryVariants;
				if (variants[0].live) entry.reyesBin = variants[0].bin;
				if (variants[1].live) entry.voxelBin = variants[1].bin;
				// Until its program's variant is live, a row with a proxy instance lists those pixels under the proxy's variant,
				// whose bins read the proxy instance (stage 14b).
				if (proxyVariants && m_rowProxies.contains(row)) {
					if (!variants[0].live && (*proxyVariants)[0].live) entry.reyesBin = (*proxyVariants)[0].bin;
					if (!variants[1].live && (*proxyVariants)[1].live) entry.voxelBin = (*proxyVariants)[1].bin;
				}
				// Its displacement is live once the passes run a dispatch with its case and its Reyes fetch variant is live, so the
				// dicing (clodHostDisplacement.hlsli) and the fetch (materials_program_pixel.hlsli) read the same entry. The entry
				// carries what the dicing needs beside the case (OP6.4): the UV set the slice reads (program metadata) and the
				// slice's bound over the instance's values and the renderer's scales (0, no Reyes candidate, for a slice
				// with none, which the runtime's registration notes), so no displacing pass reads the material row for a program's
				// displacement. A slice that reads no UV set names none (CLOD_NO_UV_SET, clodClusterFormat.hlsli).
				const uint32_t caseId = m_programs[programIndex]->DisplacementCase();
				if (caseId != 0u && variants[0].live && std::ranges::binary_search(activeCases, caseId)) {
					const uint32_t instanceRow = entry.instance - 1u;
					constexpr uint32_t kNoUvSet = 0xFFFFFFFEu; // CLOD_NO_UV_SET
					const uint32_t sliceUvSet = m_programs[programIndex]->rt->source.source.displacementUvSet;
					const float bound = m_runtime.DisplacementBound(instanceRow).value_or(0.0f);
					displacement[row] = { caseId, instanceRow, sliceUvSet != org::materials::graph::kInvalid ? sliceUvSet : kNoUvSet, std::isfinite(bound) ? std::abs(bound) : 0.0f };
					++displacementLive;
				}
			}
			// Rows whose program's raster key differs from their material's (OP6.5) draw in the key's bucket for their geometry key
			// once it is built, whether their binding is live or pending: their raster flags (the coverage row) follow the program
			// from the bind. Forward and coverage programs have buckets of their own and name no key (MaterialManager).
			uint32_t keyLive = 0;
			for (const auto& [row, flags] : m_rowKeyFlags) {
				if (row >= forwardBuckets.size() || forwardBuckets[row].unskinned != 0u || forwardBuckets[row].skinned != 0u) continue;
				if (const auto key = m_keyBuckets.find(flags); key != m_keyBuckets.end() && key->second.bucket != UINT32_MAX)
					forwardBuckets[row].unskinned = key->second.bucket + 1u;
				if (const auto key = m_keyBuckets.find(flags | MaterialRasterFlagsSkinned); key != m_keyBuckets.end() && key->second.bucket != UINT32_MAX)
					forwardBuckets[row].skinned = key->second.bucket + 1u;
				keyLive += forwardBuckets[row].unskinned != 0u || forwardBuckets[row].skinned != 0u ? 1u : 0u;
			}
			if (keyLive != m_keyLiveRows) spdlog::info("Material programs: {} material rows draw with their program's raster key", keyLive);
			m_keyLiveRows = keyLive;
			// Rows waiting for a blended program, with no live binding of their own on it: held in its bucket.
			for (const auto& [row, target] : m_rowInstances) {
				if (row >= forwardBuckets.size() || target.program >= m_programs.size() || !m_programs[target.program]->forward.eligible) continue;
				if (forwardBuckets[row].unskinned != 0u && forwardBuckets[row].skinned != 0u) continue;
				const uint32_t live = entries[row].instance;
				if (live != 0u && live - 1u < instanceRows.size() && instanceRows[live - 1u].program < m_programs.size()
					&& m_programs[instanceRows[live - 1u].program]->forward.eligible)
					continue; // live on a blended program (handled above)
				holdForward(row, target.program);
			}
			m_forwardHeldRows = forwardHeld;
			// What each row's drawn shape depends on, where its program can change it (NoteShapes).
			for (uint32_t row = 0; row < rows; ++row) {
				if (entries[row].instance == 0u || entries[row].instance - 1u >= instanceRows.size()) continue;
				const uint32_t programIndex = instanceRows[entries[row].instance - 1u].program;
				if (programIndex >= m_programs.size()) continue;
				const Program::Shape& shape = m_programs[programIndex]->shape;
				const DisplacementEntry& displaced = displacement[row];
				if (!shape.coverage && displaced.displacementCase == 0u) continue;
				RowShape made;
				made.timed = shape.timed;
				made.bound = displaced.bound;
				const auto repacks = m_rowRepacks.find(row);
				made.key = { programIndex, entries[row].instance, repacks != m_rowRepacks.end() ? repacks->second : 0u, displaced.displacementCase,
					std::bit_cast<uint32_t>(displaced.bound), forwardBuckets[row].unskinned, forwardBuckets[row].skinned };
				if (const auto values = m_dynamicValues.find(row); values != m_dynamicValues.end()) {
					for (uint32_t k = 0; k < shape.values.size(); ++k) {
						const auto value = values->second.find(shape.values[k]);
						if (value == values->second.end()) continue;
						made.key.push_back(k);
						for (const float component : value->second) made.key.push_back(std::bit_cast<uint32_t>(component));
					}
				}
				shapes.emplace(row, std::move(made));
			}
			// Logged when the first rows go live and when the dispatch changes (streaming grows the count every few frames; the
			// stats carry it).
			if (displacementLive != 0u && (m_displacementLiveRows == 0u || m_loggedDisplacementDispatch != m_activeDisplacementDispatch)) {
				spdlog::info("Material programs: {} material rows displace through their program (dispatch {:016x})", displacementLive,
					m_activeDisplacementDispatch);
				m_loggedDisplacementDispatch = m_activeDisplacementDispatch;
			}
			m_displacementLiveRows = displacementLive;
			m_forwardLiveRows = forwardLive;
			if (coverageLive != m_coverageLiveRows) {
				spdlog::info("Material programs: {} material rows test coverage through their program", coverageLive);
			}
			m_coverageLiveRows = coverageLive;
			m_rayHitLiveRows = rayHitLive;
			// The gate bins' evidence (D193 (b)): bins whose rows close gates, and bins whose rows close different ones.
			uint32_t gatedBins = 0;
			for (const auto& [bin, gates] : binGates) gatedBins += gates != 0u ? 1u : 0u;
			const std::array<uint32_t, 3> gateKey{ gatedBins, static_cast<uint32_t>(binGates.size()), static_cast<uint32_t>(mixedBins.size()) };
			if (gateKey != m_loggedGateBins && gatedBins != 0u) {
				spdlog::info("Material programs: {} bound bins, {} of them gate variants (rows closing gates); {} bins mix rows closing different gates",
					gateKey[1], gateKey[0], gateKey[2]);
				m_loggedGateBins = gateKey;
			}
		}
		uint32_t proxyRows = 1024u;
		for (const auto& [row, proxyInstance] : m_rowProxies) proxyRows = (std::max)(proxyRows, row + 1u);
		std::vector<uint32_t> proxies(proxyRows, 0u);
		for (const auto& [row, proxyInstance] : m_rowProxies) proxies[row] = proxyInstance.Row() + 1u;
		// The record words of the bins this table holds (the runtime's, from program metadata).
		{
			std::vector<::org::materials::ProgramRuntime::BinProgram> bins;
			for (uint32_t index = 0; index < m_programs.size(); ++index) {
				const Program& program = *m_programs[index];
				if (program.retired) continue;
				if (program.bin != UINT32_MAX) bins.push_back({ program.bin, index });
				for (const auto& [closed, gate] : program.gateBins) {
					if (gate.bin != UINT32_MAX) bins.push_back({ gate.bin, index });
				}
				for (const auto& variant : program.geometryVariants) {
					if (variant.bin != UINT32_MAX) bins.push_back({ variant.bin, index });
				}
			}
			m_runtime.BinRecordWords(bins, m_binRecordWords);
		}
		// The footprint words cover every instance row (reports of the old size are dropped with the new version). They are posted
		// before the group, so a publication naming the group's new rows names them too. (The record bases, per bin, are the materials
		// module's classification buffers, OP6b.3b.)
		if (m_footprintFeedback.Grow(m_runtime)) PostFootprints();
		std::vector<uint32_t> bucketFlags(std::max<size_t>(m_publishedBucketFlags.size(), 64u), 0u);
		std::ranges::copy(m_publishedBucketFlags, bucketFlags.begin());
		// The row records: one per material row the bindings or the proxies name (at least 1024, as each table had).
		size_t recordCount = std::max(entries.size(), proxies.size());
		std::vector<uint32_t> composeRows; // of the opted-in materials in use
		for (const auto& [material, sources] : m_composeMaterials) {
			if (const auto row = m_materialRows.find(material); row != m_materialRows.end()) composeRows.push_back(row->second);
		}
		for (const uint32_t row : composeRows) recordCount = std::max<size_t>(recordCount, size_t{ row } + 1u);
		for (const auto& [row, rowScales] : m_paletteDisplacementRows) recordCount = std::max<size_t>(recordCount, size_t{ row } + 1u);
		std::vector<RowRecord> records(recordCount);
		// The compose word (OP7.6): an object drawing the row opted into a Field source, so its pixels list for the compose pass.
		for (const uint32_t row : composeRows) records[row].compose = 1u;
		for (size_t row = 0; row < records.size(); ++row) {
			RowRecord& record = records[row];
			if (row < entries.size()) {
				record.binding = entries[row];
				record.rayHitBin = rayHitBins[row];
				record.displacement = displacement[row];
				record.forwardBuckets = forwardBuckets[row];
				record.coverage = coverageEntries[row];
				record.closedGates = closedGates[row];
			}
			if (row < proxies.size()) record.proxyRow = proxies[row];
		}
		for (const auto& [row, rowScales] : m_paletteDisplacementRows)
			records[row].displacement = LargestDisplacement(std::span<const DisplacementEntry>(displacement), rowScales);
		NoteDisplacementBounds(std::move(displacement));
		// The runtime's storage, the record words and the table's families, in one group post (the module's).
		GiveDynamicValues();
		::org::materials::ProgramStorage storage;
		m_runtime.BuildStorage(storage);
		::org::materials::Module::Intents intents;
		intents.emplace_back(m_hostFamilies[kRowRecords], ImageIntent(records));
		intents.emplace_back(m_hostFamilies[kBucketFlags], ImageIntent(bucketFlags));
		// The named geometry streams per mesh template row (OP8.3), at least the 64 words the family starts with.
		m_meshStreamsRevision = BrMeshStreamsRevision();
		std::vector<uint32_t> meshStreams = BrMeshStreamWords();
		if (meshStreams.size() < 64u) meshStreams.resize(64u, 0u);
		intents.emplace_back(m_hostFamilies[kMeshStreams], ImageIntent(meshStreams));
		m_module->PostProgramStorage(storage, m_binRecordWords, std::move(intents));
		m_runtime.CommitValues();
		NoteShapes(std::move(shapes));
		m_runtime.StampReleased(m_publication->PostedRootRevision());
		++m_storagePosts;
	}

	void BrMaterialProgramTable::NoteDisplacementBounds(std::vector<DisplacementEntry> live) {
		// The rows' targets too: each goes live on its own once its pipelines are there. None does while the passes run no dispatch.
		if (m_activeDisplacementDispatch != 0u) {
			for (const auto& [row, target] : m_rowInstances) {
				if (target.program >= m_programs.size() || m_programs[target.program]->DisplacementCase() == 0u) continue;
				const float bound = std::abs(m_runtime.DisplacementBound(target.instance).value_or(0.0f));
				if (!std::isfinite(bound)) continue;
				if (row >= live.size()) live.resize(size_t{ row } + 1u);
				live[row].displacementCase = m_programs[target.program]->DisplacementCase();
				live[row].bound = (std::max)(live[row].bound, bound);
			}
		}
		std::vector<std::pair<uint32_t, float>> bounds;
		for (uint32_t row = 0; row < live.size(); ++row) {
			if (live[row].displacementCase != 0u && live[row].bound > 0.0f && !m_paletteDisplacementRows.contains(row)) bounds.emplace_back(row, live[row].bound);
		}
		for (const auto& [row, rowScales] : m_paletteDisplacementRows) {
			if (const float bound = LargestDisplacement(std::span<const DisplacementEntry>(live), rowScales).bound; bound > 0.0f) bounds.emplace_back(row, bound);
		}
		std::ranges::sort(bounds);
		if (bounds == m_displacementBounds) return;
		m_displacementBounds = bounds;
		m_changedDisplacementBounds = std::move(bounds);
	}

	void BrMaterialProgramTable::NoteShapes(std::unordered_map<uint32_t, RowShape> shapes) {
		if (shapes == m_rowShapes && m_shapeObjects.empty()) return;
		// A row's shape changes when what it depends on does, and when the row starts or stops having one of its own.
		MaterialShapeChanges changes = m_shapeChanges ? std::move(*m_shapeChanges) : MaterialShapeChanges{};
		changes.timed.clear();
		changes.displacing.clear();
		for (const auto& [row, shape] : shapes) {
			if (shape.timed) changes.timed.push_back(row);
			if (shape.bound > 0.0f) changes.displacing.emplace_back(row, shape.bound);
			if (const auto before = m_rowShapes.find(row); before == m_rowShapes.end() || before->second != shape) changes.changed.push_back(row);
		}
		for (const auto& [row, shape] : m_rowShapes) {
			if (!shapes.contains(row)) changes.changed.push_back(row);
		}
		changes.changedObjects.insert(changes.changedObjects.end(), m_shapeObjects.begin(), m_shapeObjects.end());
		changes.rootRevision = m_publication->PostedRootRevision();
		m_shapeObjects.clear();
		m_rowShapes = std::move(shapes);
		m_shapeChanges = std::move(changes);
	}

	void BrMaterialProgramTable::SetDynamicValue(uint32_t materialRow, const std::string& slot, std::optional<std::array<float, 4>> value) {
		if (value) {
			m_dynamicValues[materialRow][slot] = *value;
		} else if (auto it = m_dynamicValues.find(materialRow); it != m_dynamicValues.end()) {
			it->second.erase(slot);
			if (it->second.empty()) m_dynamicValues.erase(it);
		}
		m_dirty = true;
	}

	void BrMaterialProgramTable::SetInstanceValue(uint64_t objectId, const std::string& slot, std::optional<std::array<float, 4>> value) {
		m_runtime.SetObjectValue(objectId, slot, value);
		const bool shapes = std::ranges::any_of(m_programs, [&](const auto& program) {
			return !program->retired && std::ranges::find(program->shape.objectValues, slot) != program->shape.objectValues.end();
		});
		if (shapes) m_shapeObjects.insert(objectId);
		m_dirty = true;
	}

	bool BrMaterialProgramTable::SetInstanceOverlay(uint64_t objectId, const ::org::materials::OverlayBinding* binding, std::span<const uint32_t> materialIDs) {
		if (binding && !MaterialOverlaySources()->Find(binding->source)) return false;
		m_runtime.SetObjectOverlay(objectId, binding ? ::org::materials::PackOverlayRecord(*binding) : std::vector<std::array<uint32_t, 4>>{});
		// The rows of the materials the object draws list their pixels for the compose pass while any object drawing them opts in (the
		// row records' compose word, OP7.6): no program changes, nothing compiles. Kept by material: a material's row can change
		// while the object stays opted in.
		if (const auto previous = m_objectOverlays.find(objectId); previous != m_objectOverlays.end()) {
			for (const uint32_t material : previous->second.materials) {
				if (const auto sources = m_composeMaterials.find(material); sources != m_composeMaterials.end()) {
					if (const auto count = sources->second.find(previous->second.source); count != sources->second.end() && --count->second == 0u)
						sources->second.erase(count);
					if (sources->second.empty()) m_composeMaterials.erase(sources);
				}
			}
			m_objectOverlays.erase(previous);
		}
		if (binding) {
			std::vector<uint32_t> materials(materialIDs.begin(), materialIDs.end());
			std::ranges::sort(materials);
			materials.erase(std::unique(materials.begin(), materials.end()), materials.end());
			for (const uint32_t material : materials) {
				++m_composeMaterials[material][binding->source];
			}
			m_objectOverlays[objectId] = { binding->source, std::move(materials) };
		}
		if (!m_composeMaterials.empty()) g_composeRowsSeen.store(true, std::memory_order_release);
		m_dirty = true;
		return true;
	}

	void BrMaterialProgramTable::GiveDynamicValues() {
		// The runtime packs the records; the table gives each instance row the dynamic values of the material row that binds it
		// (live, target or pending; the first such row when several share an instance).
		std::vector<std::pair<::org::materials::InstanceHandle, ::org::materials::ProgramRuntime::Values>> values;
		if (!m_dynamicValues.empty()) {
			std::unordered_set<uint32_t> seen; // instance rows
			const auto give = [&](uint32_t materialRow, ::org::materials::InstanceHandle instance) {
				const auto found = m_dynamicValues.find(materialRow);
				if (found == m_dynamicValues.end() || !seen.insert(instance.Row()).second) return;
				values.emplace_back(instance, found->second);
			};
			for (const auto& [materialRow, instance] : m_liveRows) give(materialRow, instance);
			for (const auto& [materialRow, target] : m_rowInstances) give(materialRow, target.instance);
			for (const PendingBinding& pending : m_pending) {
				for (uint32_t materialRow : pending.materialRows) give(materialRow, pending.instance);
			}
		}
		m_runtime.SetDynamicValues(std::move(values));
	}

	const org::modules::ShaderInterface& BrProgramHostInterface() {
		static const org::modules::ShaderInterface programHost = [] {
			using org::modules::ShaderInterfaceAccess;
			org::modules::ShaderInterface made;
			made.id = std::string(::org::materials::kProgramHostInterface);
			made.include = "MaterialsHost/materials_program_host.hlsli";
			made.defines.emplace_back("MATERIALS_PROGRAM_HOST_FILE", "\"MaterialsHost/materials_program_host.hlsli\"");
			for (const std::string_view name : { program_res::RowRecords, program_res::Rows, program_res::Constants, program_res::Spans,
					 program_res::DynamicOffsets, program_res::Dynamic, program_res::InstanceRecords })
				made.resources.push_back({ .name = std::string(name), .access = ShaderInterfaceAccess::ShaderResource });
			// Named geometry streams per mesh (OP8.3: MaterialsProgramMeshStream; the table always exists, empty while no program reads
			// a stream).
			made.resources.push_back({ .name = std::string(program_res::MeshStreams), .access = ShaderInterfaceAccess::ShaderResource });
			// Footprint feedback (MATERIALS_PROGRAM_FOOTPRINTS), which texture streaming's requests come from.
			made.resources.push_back({ .name = std::string(program_res::Footprints), .access = ShaderInterfaceAccess::UnorderedAccess });
			return made;
		}();
		return programHost;
	}

	std::vector<org::modules::ShaderInterfaceResource> BrProgramHostPointResources() {
		std::vector<org::modules::ShaderInterfaceResource> resources = BrProgramHostInterface().resources;
		std::erase_if(resources, [](const org::modules::ShaderInterfaceResource& resource) {
			// The per-instance table stays: a point reads none of it (it has no scene id), but a slice with a per-frame value has the
			// record load's code for both, and its pipeline declares what the code names.
			return resource.name == program_res::Footprints || resource.name == program_res::MeshStreams;
		});
		return resources;
	}

	void RegisterBrMaterialsShaderInterfaces(org::modules::IShaderInterfaceService& service) {
		service.RegisterInterface(BrProgramHostInterface());
	}

} // namespace br::render
