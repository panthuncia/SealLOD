#include "Integrations/Materials/Programs/BrMaterialPrograms.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <format>
#include <mutex>
#include <span>
#include <string>
#include <unordered_set>

#include <spdlog/spdlog.h>

#include <BasicRenderer/Assets/CachePaths.h>
#include <BasicRenderer/Assets/MaterialOverlay.h>
#include <BasicRenderer/Diagnostics/ReadbackCaptures.h>
#include <Materials/MaterialDynamicRecord.h>
#include <Materials/MaterialEvaluation.h>
#include <Materials/Materials.h>
#include <Materials/ProxyProgram.h>
#include <Materials/SurfaceContract.h>
#include <SlabCore/MaterialLibrary.h>
#include <SlabCore/MaterialProviders.h>

#include "BasicRenderer/Extensions/VirtualGeometry/CLodRasterPipelines.h"
#include "BasicRenderer/Pipeline/PSOFlags.h"
#include "BasicRenderer/Pipeline/RasterBucketFlags.h"
#include "Integrations/Materials/Evaluation/BrMaterialEvaluation.h"
#include "Integrations/Materials/MaterialDescriptionGraph.h"
#include "Integrations/Materials/Programs/BrProgramHostInterface.h"
#include "Pipeline/ShaderCompilation/RendererShaderStore.h"
#include "Render/MemoryIntrospectionAPI.h"
#include "Runtime/Publication/BrModulePublicationService.h"

namespace br::render {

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
		std::atomic<bool> g_fourClosures{ false };
		// The programs published for the path tracer (stage 9).
		std::mutex g_pathTraceProgramsMutex;
		std::shared_ptr<const BrMaterialPathTracePrograms> g_pathTracePrograms = std::make_shared<BrMaterialPathTracePrograms>();
		// The screen overlay's layers (OP7.5), as last published.
		std::mutex g_overlayLayersMutex;
		std::shared_ptr<const std::vector<::materials::evaluation::OverlayLayer>> g_overlayLayers =
			std::make_shared<std::vector<::materials::evaluation::OverlayLayer>>();
		std::atomic<bool> g_overlayLayersPresent{ false };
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

		// The process's overlay sources (Materials/OverlaySources.h; MaterialOverlay.h), registered at any time (OP7.4, W23): no
		// program's identity depends on them. A source is never changed or removed, so a set of source names always means the same
		// sources. A compose variant holds only the sources its rows opt into (OP7.5, W45): its dispatch is written over that set,
		// once per set (by its text).
		struct OverlaySourceRegistry {
			std::mutex mutex;
			std::shared_ptr<const ::materials::OverlaySourceSet> set = std::make_shared<::materials::OverlaySourceSet>();
			std::unordered_map<std::string, std::shared_ptr<const ::materials::ProgramDispatch>> dispatches; // by DispatchText
		};
		OverlaySourceRegistry& OverlaySources() {
			static OverlaySourceRegistry registry;
			return registry;
		}
		// The current sources, as one snapshot.
		std::shared_ptr<const ::materials::OverlaySourceSet> OverlaySourceSnapshot() {
			auto& registry = OverlaySources();
			std::scoped_lock lock(registry.mutex);
			return registry.set;
		}

		// The registered sources named in `names` ('\n'-separated, as BrMaterialProgramTable's compose keys), in registration order.
		::materials::OverlaySourceSet OverlaySourceSubset(const ::materials::OverlaySourceSet& sources, std::string_view names) {
			::materials::OverlaySourceSet subset;
			for (const ::materials::OverlaySourceDesc& source : sources.Sources()) {
				bool named = false;
				for (size_t start = 0; start <= names.size();) {
					const size_t end = std::min(names.find('\n', start), names.size());
					named = named || names.substr(start, end - start) == source.name;
					start = end + 1;
				}
				if (named) subset.Add(source);
			}
			return subset;
		}

		// The defines composing a compose variant's kernel with its sources (OP7.4: only compose variants, the programs of rows
		// whose objects opted in, compose; W22; OP7.5: only the sources those rows opt into, W45). MATERIALS_OVERLAY_BLEND_HEIGHT:
		// the program's blend.height export (EvaluateBlend's index), which the height policy reads.
		void AppendOverlayDefines(std::vector<org::modules::PipelineShaderDefine>& defines, const slab::mg::GeneratedProgram* source,
			const ::materials::OverlaySourceSet& sources) {
			if (sources.Empty()) return;
			std::shared_ptr<const ::materials::ProgramDispatch> dispatch;
			{
				auto& registry = OverlaySources();
				std::scoped_lock lock(registry.mutex);
				const std::string text = sources.DispatchText();
				auto& made = registry.dispatches[text];
				if (!made) {
					std::string error;
					made = BrMaterialProgramSources().WriteOverlayDispatch(text, sources.Sources().size(), error);
					if (made) {
						spdlog::info("Material programs: overlay dispatch {:016x} over {} source(s)", made->id, sources.Sources().size());
					} else {
						spdlog::error("Material programs: cannot write the overlay dispatch ({}); compose variants do not compose", error);
						registry.dispatches.erase(text);
						return;
					}
				}
				dispatch = made;
			}
			if (!dispatch) return;
			defines.push_back({ L"MATERIALS_KERNEL_COMPOSE", L"1" });
			defines.push_back({ L"MATERIALS_OVERLAY_DISPATCH", dispatch->defineValue });
			defines.push_back({ L"MATERIALS_KERNEL_OVERLAY_MAX_CLOSURES", std::to_wstring(sources.MaxClosures()) });
			if (source) {
				const auto height = std::find(source->blends.begin(), source->blends.end(), "height");
				if (height != source->blends.end())
					defines.push_back({ L"MATERIALS_OVERLAY_BLEND_HEIGHT", std::format(L"{}u", height - source->blends.begin()) });
			}
		}

		// Whether a define is one AppendOverlayDefines adds.
		bool IsOverlayDefine(const org::modules::PipelineShaderDefine& d) {
			return d.name == L"MATERIALS_KERNEL_COMPOSE" || d.name == L"MATERIALS_OVERLAY_DISPATCH" || d.name == L"MATERIALS_KERNEL_OVERLAY_MAX_CLOSURES" ||
				d.name == L"MATERIALS_OVERLAY_BLEND_HEIGHT";
		}

		// A program bin's defines: the module's, BasicRenderer's program host (OD25: a shader that runs programs names its host), and
		// no embedded debug info (PSOManager.cpp, BR_SHADER_OMIT_DEBUG_INFO). Program bins are many and generated; debug info is
		// about a third of each compile (Materials_Cutover.md stage 5b, P3). BR_PROGRAM_SHADER_DEBUG_INFO=1 keeps it; the define
		// is in the store key, so either choice keeps its own artifacts. A compose variant's adds the overlay defines (EnsureProgram).
		std::vector<org::modules::PipelineShaderDefine> HostProgramBinDefines(std::string_view includePath, const slab::mg::GeneratedProgram& source) {
			auto defines = ::materials::evaluation::ProgramBinDefines(includePath, source.ns);
			for (const auto& [name, value] : BrProgramHostInterface().defines)
				defines.push_back({ std::wstring(name.begin(), name.end()), std::wstring(value.begin(), value.end()) });
			static const bool keepDebugInfo = [] {
				const char* value = std::getenv("BR_PROGRAM_SHADER_DEBUG_INFO");
				return value && value[0] == '1';
			}();
			if (!keepDebugInfo) defines.push_back({ L"BR_SHADER_OMIT_DEBUG_INFO", L"1" });
			return defines;
		}

		// A forward bucket's defines (stage 6): the bin's, with the forward host in place of the evaluation entry.
		// Forward/AVBOIT does not compose (W24): its throughput-only kernel has no compose step.
		std::vector<org::modules::PipelineShaderDefine> ForwardDefinesFromBin(std::vector<org::modules::PipelineShaderDefine> defines) {
			std::erase_if(defines, [](const org::modules::PipelineShaderDefine& d) { return d.name == L"MATERIALS_EVALUATE_PROGRAM" || IsOverlayDefine(d); });
			defines.push_back({ L"BR_MATERIALS_FORWARD_PROGRAM", L"1" });
			return defines;
		}

		// A coverage bucket's defines (OP6.3b): the bin's, with the coverage host in place of the evaluation entry, and the raster
		// sample the program's coverage slice reads.
		std::vector<org::modules::PipelineShaderDefine> CoverageDefinesFromBin(std::vector<org::modules::PipelineShaderDefine> defines,
			const slab::mg::Program& program) {
			std::erase_if(defines, [](const org::modules::PipelineShaderDefine& d) { return d.name == L"MATERIALS_EVALUATE_PROGRAM" || IsOverlayDefine(d); });
			defines.push_back({ L"BR_MATERIALS_COVERAGE_PROGRAM", L"1" });
			defines.push_back({ L"CLOD_HOST_RASTER_SAMPLE_REQUIREMENTS", std::format(L"{:#x}u", BrCoverageRasterSampleRequirements(program)) });
			return defines;
		}

		// The module's log lines, through the renderer's log.
		void ModuleLog(::materials::LogLevel level, const std::string& message) {
			switch (level) {
			case ::materials::LogLevel::Info: spdlog::info("{}", message); break;
			case ::materials::LogLevel::Warn: spdlog::warn("{}", message); break;
			case ::materials::LogLevel::Error: spdlog::error("{}", message); break;
			}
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
		const ::materials::RuntimeProgram* rt = nullptr; // the runtime's entry: source, name, record words, layouts, feedback
		uint64_t key = 0;     // the bin's key (MaterialBinKeys.h)
		uint32_t bin = UINT32_MAX;
		bool requested = false;
		org::modules::ModulePipeline pipeline;
		bool retired = false;      // the runtime retired it: bin released, pipeline dropped; the index is never reused
		bool live = false;         // a binding into its bin went live
		bool hostEvaluationDebug = false; // its binding's (MaterialProgramBinding::hostEvaluationDebug)
		// Compose variants (OP7.4): a program's variant for rows whose objects opt into overlay sources, made at the first such
		// row, one per set of sources the rows opt into (OP7.5, W45; the key: the sources' names, sorted, '\n'-separated). A
		// variant names its base and its key; a base its variants by key.
		uint32_t composeBase = UINT32_MAX;
		std::string composeKey;
		std::map<std::string, uint32_t> composeVariants;
		bool noCompose = false; // the proxy and blended programs (W24) have no compose variant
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
		uint32_t DisplacementCase() const { return rt->displacementCase; } // stage 4c2; 0: no displacement output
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
			bool eligible = false;                 // masked, programmable coverage, no displacement, a slot in the raster flags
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
				char* value = nullptr;
				size_t length = 0;
				uint32_t result = 600u;
				if (_dupenv_s(&value, &length, "BR_MATERIAL_PROGRAM_RETIRE_COMMITS") == 0 && value != nullptr) {
					const unsigned long parsed = std::strtoul(value, nullptr, 10);
					// At least 8: past the frames in flight, so the reclaimed slot is free of any recording (registry Reclaim).
					if (parsed > 0ul) result = (std::max)(8u, static_cast<uint32_t>(parsed));
				}
				free(value);
				return result;
			}();
			return commits;
		}

		std::mutex g_lastStatsMutex;
		BrMaterialProgramTableStats g_lastStats;
	}

	::materials::ProgramSourceStore& BrMaterialProgramSources() {
		static ::materials::ProgramSourceStore store(br::shaderstore::SourceRoot() / L"generated", GetCacheRootPath() / L"shaders", ModuleLog);
		return store;
	}

	std::shared_ptr<const BrMaterialDisplacementDispatch> BrMaterialDisplacementDispatchTarget() { return BrMaterialProgramSources().DisplacementTarget(); }

	void SetBrMaterialDisplacementDispatchActive(std::function<uint64_t()> active) {
		auto& registry = ActiveDisplacement();
		std::scoped_lock lock(registry.mutex);
		registry.active = std::move(active);
	}

	std::shared_ptr<const BrMaterialDisplacementDispatch> WriteContentDisplacementDispatch(std::span<const slab::mg::GeneratedProgram> sources,
		std::string& error) {
		return BrMaterialProgramSources().WriteDisplacementSet(sources, error);
	}

	std::shared_ptr<const BrMaterialCoverageDispatch> BrMaterialCoverageDispatchTarget() { return BrMaterialProgramSources().CoverageTarget(); }

	std::vector<org::modules::PipelineShaderDefine> BrMaterialCoverageDispatchDefines() {
		const auto dispatch = BrMaterialCoverageDispatchTarget();
		return dispatch ? BrMaterialCoverageDispatchDefines(*dispatch) : std::vector<org::modules::PipelineShaderDefine>{};
	}

	std::vector<org::modules::PipelineShaderDefine> BrMaterialCoverageDispatchDefines(const BrMaterialCoverageDispatch& dispatch) {
		// Every raster sample field a programmable coverage may read: a ray hit fills the ones its row asks for (record.coverage.y).
		// Set here, not in the shader: a pass may include clodRasterSample.hlsli before the ray hit hook.
		return { { kMaterialCoverageDispatchDefine, dispatch.defineValue }, { L"CLOD_HOST_RASTER_SAMPLE_REQUIREMENTS", L"0xF3u" } };
	}

	std::shared_ptr<const BrMaterialCoverageDispatch> WriteContentCoverageDispatch(std::span<const slab::mg::GeneratedProgram> cases,
		std::string& error) {
		return BrMaterialProgramSources().WriteCoverageSet(cases, error);
	}

}

namespace br::diagnostics {
	MaterialProgramStats LastMaterialProgramStats() {
		using namespace br::render;
		std::scoped_lock lock(g_lastStatsMutex);
		return g_lastStats;
	}
}

namespace br::render {
	uint64_t BrMaterialTableMinCapacity() {
		static const uint64_t value = [] {
			char* text = nullptr;
			size_t length = 0;
			uint64_t parsed = 0;
			if (_dupenv_s(&text, &length, "BR_MATERIAL_PROGRAM_TABLE_MIN_CAPACITY") == 0 && text) parsed = std::strtoull(text, nullptr, 10);
			std::free(text);
			return parsed;
		}();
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
		// A screen overlay layer (OP7.5): the program on a primary pixel inside the layer's box, its UVs the box's; a layer does not
		// compose.
		if ((key & kMaterialProgramOverlayLayer) != 0u) {
			std::erase_if(defines, IsOverlayDefine);
			defines.push_back({ L"MATERIALS_HOST_OVERLAY_LAYER", L"1" });
		}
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
		if (alphaTest) flags |= MaterialRasterFlagsAlphaTest | MaterialRasterFlagsDoubleSided;
		if (twoSided) flags |= MaterialRasterFlagsDoubleSided;
		return flags;
	}

	uint32_t BrCoverageRasterSampleRequirements(const slab::mg::Program& program) {
		// CLodShaders/include/clodRasterSample.hlsli's bits.
		constexpr uint32_t kSamplePosition = 0x1u, kSampleInstance = 0x2u, kSampleUvSet0 = 0x10u, kSampleUvSets = 0xF0u;
		const slab::mg::ProgramSlice* slice = program.FindSlice("coverage");
		if (!slice || !slice->present) return 0u;
		const uint32_t bits = slice->requirements.bits;
		uint32_t sample = 0u;
		// World values (position, the geometric normal, the view direction) need the instance's model.
		if ((bits & (slab::mg::kRequirePosition | slab::mg::kRequireNormal | slab::mg::kRequireTangent | slab::mg::kRequireView |
			slab::mg::kRequireViewTangent)) != 0u)
			sample |= kSamplePosition | kSampleInstance;
		if ((bits & slab::mg::kRequireInstance) != 0u) sample |= kSampleInstance;
		// Per-instance constants are found by the instance's stable scene id (MaterialsHostStableSceneId).
		if (!program.Constants(slab::mg::ConstantClass::PerInstance).slots.empty()) sample |= kSampleInstance;
		if ((bits & slab::mg::kRequireTexcoord) != 0u) {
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

	bool BrMaterialProgramHasCoverageBuckets(const slab::mg::Program& program, uint32_t displacementCase) {
		return program.alphaMode == slab::mg::AlphaMode::Mask && program.coverage.cls == slab::mg::CoverageClass::Programmable &&
			displacementCase == 0u;
	}

	uint32_t RegisterBrMaterialCoveragePrecompileSlot(const std::vector<org::modules::PipelineShaderDefine>& binDefines,
		const slab::mg::Program& program) {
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

	slab::mg::ProviderRegistry& ContentProgramProviders() {
		static slab::mg::ProviderRegistry registry = [] {
			slab::mg::ProviderRegistry r;
			slab::mg::RegisterHostProviders(r);
			// BasicRenderer's own per-sample values (materials_program_host.hlsli MaterialsHostInput): the parallax scale and fade
			// the converter names in br_openpbr_surface's arguments (MaterialDescriptionGraph.h).
			for (const char* name : { br::materials::kParallaxScaleInput, br::materials::kParallaxFadeInput }) {
				slab::mg::ProviderRegistration p;
				p.name = name;
				p.type = { slab::mg::BaseType::Float, slab::mg::Space::None };
				p.requirements.bits = slab::mg::kRequireView | slab::mg::kRequirePosition;
				r.Register(std::move(p));
			}
			// The terrain program's nodes (OP7.2, OD28): Function providers of the terrain graph's custom node definitions
			// (MaterialDescriptionGraph.h kTerrain*Node), implemented in MaterialsHost/terrain_surface_node.hlsli over the terrain
			// module's terrain.sample. BasicRenderer registers them: the terrain module names no materials type (W26).
			const std::pair<const char*, const char*> terrainNodes[] = {
				{ br::materials::kTerrainSurfaceNode, "BrTerrainSurfaceNode" },
				{ br::materials::kTerrainHeightNode, "BrTerrainHeightNode" },
				{ br::materials::kTerrainOcclusionNode, "BrTerrainOcclusionNode" },
			};
			for (const auto& [name, function] : terrainNodes) {
				slab::mg::ProviderRegistration p;
				p.name = name;
				p.type = { name == std::string_view(br::materials::kTerrainSurfaceNode) ? slab::mg::BaseType::Surface : slab::mg::BaseType::Float,
					slab::mg::Space::None };
				p.shape = slab::mg::ProviderShape::Function;
				p.hlslFile = "MaterialsHost/terrain_surface_node.hlsli";
				p.hlslFunction = function;
				p.requirements.bits = slab::mg::kRequirePosition | slab::mg::kRequireNormal | slab::mg::kRequireColor | slab::mg::kRequireGradients;
				r.Register(std::move(p));
			}
			return r;
		}();
		return registry;
	}

	const slab::mg::CompileOptions& ContentProgramOptions() {
		static const slab::mg::CompileOptions options = [] {
			slab::mg::CompileOptions o;
			o.families.push_back(slab::mg::library::OpenPBRSurfaceFamily());
			// No overlay shapes (OP7.4): a program's overlay plans are its compose variant's (slab::mg::ComposeProgram), made for
			// the rows whose objects opt in.
			return o;
		}();
		return options;
	}

	bool RegisterMaterialOverlaySource(::materials::OverlaySourceDesc source, std::string* error) {
		auto& registry = OverlaySources();
		std::scoped_lock lock(registry.mutex);
		const std::string name = source.name;
		auto next = std::make_shared<::materials::OverlaySourceSet>(*registry.set);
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

	std::shared_ptr<const ::materials::OverlaySourceSet> MaterialOverlaySources() { return OverlaySourceSnapshot(); }

	std::vector<org::modules::PipelineShaderDefine> WriteContentProgramSource(const slab::mg::GeneratedProgram& source, std::string& error) {
		const ::materials::ProgramSourceStore::Written written = BrMaterialProgramSources().Ensure(source);
		if (!written.ok) {
			error = "cannot write the program's file: " + written.error;
			return {};
		}
		if (!written.archiveError.empty()) {
			error = "cannot archive the program's file: " + written.archiveError;
			return {};
		}
		return HostProgramBinDefines(written.includePath, source);
	}

	ContributorProgram RegisterContributorProgram(const slab::mg::library::OpenPBRSurfaceArguments& arguments) {
		ContributorProgram result;
		const slab::mg::CompileResult compiled =
			slab::mg::CompileMaterial(slab::mg::library::BuildOpenPBRSurface(arguments), ContentProgramProviders(), ContentProgramOptions());
		if (!compiled.Ok() || slab::mg::HasErrors(compiled.diagnostics) || compiled.proxy) {
			result.error = "the program does not compile";
			for (const auto& diagnostic : compiled.diagnostics) result.error += "; " + diagnostic.message;
			return result;
		}
		const slab::mg::GeneratedProgram source = slab::mg::GenerateProgramHlsl(*compiled.program, ContentProgramProviders());
		if (!source.ok) {
			result.error = "the program's HLSL was not generated";
			return result;
		}
		result.defines = WriteContentProgramSource(source, result.error);
		if (result.defines.empty()) return result;
		// The contributor's pass is not a bin: no evaluation entry, and the contributor names its own program host. Its host has
		// no overlay query: contributors do not compose (W25).
		std::erase_if(result.defines, [](const org::modules::PipelineShaderDefine& d) {
			return d.name == L"MATERIALS_EVALUATE_PROGRAM" || d.name == L"MATERIALS_PROGRAM_HOST_FILE" || IsOverlayDefine(d);
		});
		result.key = source.key;
		const std::vector<uint8_t>& block = compiled.instance.block;
		result.block.assign((block.size() + 15u) / 16u * 4u, 0u);
		if (!block.empty()) std::memcpy(result.block.data(), block.data(), block.size());
		for (const auto& binding : compiled.instance.bindings) result.roles.push_back(binding.file);
		for (const auto& slot : compiled.program->Constants(slab::mg::ConstantClass::PerInstance).slots) {
			result.instanceSlots.push_back({ slot.name, slot.offset });
		}
		result.ok = true;
		return result;
	}

	namespace {
		// The module's proxy program (Materials/ProxyProgram.h), compiled with the content programs' providers and options, and
		// its binding.
		struct ProxyProgramState {
			::materials::ProxyProgram program;
			MaterialProgramBinding binding;
			ProxyProgramState() : program(ContentProgramProviders(), ContentProgramOptions()) {
				if (!program.Ok()) return;
				const ::materials::ProgramSource& source = program.Source();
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

	std::optional<slab::mg::Instance> MakeBrMaterialProxyInstance(const slab::mg::library::OpenPBRSurfaceArguments& arguments) {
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
	bool BrMaterialProgramsHaveFourClosures() { return g_fourClosures.load(std::memory_order_acquire); }

	std::shared_ptr<const std::vector<::materials::evaluation::OverlayLayer>> BrMaterialOverlayLayers() {
		std::scoped_lock lock(g_overlayLayersMutex);
		return g_overlayLayers;
	}

	bool BrMaterialOverlayLayersPresent() { return g_overlayLayersPresent.load(std::memory_order_acquire); }

	std::shared_ptr<const BrMaterialPathTracePrograms> BrMaterialPathTraceProgramSet() {
		std::scoped_lock lock(g_pathTraceProgramsMutex);
		return g_pathTracePrograms;
	}

	BrMaterialProgramTable::BrMaterialProgramTable(std::shared_ptr<org::modules::IModulePublicationService> publication,
		std::shared_ptr<::materials::Module> module)
		: m_runtime(::materials::ProgramRuntime::Config{ RetireIdleCommits(), kInstanceGraceCommits }), m_publication(std::move(publication)),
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

		// The instance: every stream the program reads counts as present, and textures are the procedural fixture textures
		// (fixture documents name placeholder files; materials_program_host.hlsli).
		const std::vector<std::string> streams = binding.source.streams;
		const auto resolve = [](uint32_t, const slab::mg::RoleBinding& role) {
			::materials::ProgramTextureBinding t;
			t.descriptorIndex = kProceduralTexture | (Fnv32(role.file) % 997u + 1u);
			t.samplerIndex = AddressMode(role.uaddressmode) | (AddressMode(role.vaddressmode) << 4u);
			return t;
		};
		uint32_t instanceRow = 0;
		try {
			instanceRow = AddInstance(programIndex, binding, streams, resolve);
		} catch (const std::exception& e) {
			return e.what();
		}
		for (const uint32_t row : materialRows) DropPendingRow(row);
		AddInstanceUse(instanceRow); // the pending binding's
		m_pending.push_back({ programIndex, instanceRow, materialRows });
		// Rows whose objects opted into an overlay source take the program's compose variant (OP7.4).
		for (const uint32_t row : materialRows) {
			if (Composing(row)) RetargetRow(row);
		}
		m_dirty = true;
		spdlog::info("Material programs: '{}' bound to {} material row(s), program {} ({} record words, {} closures after the fit)",
			binding.material, materialRows.size(), programIndex, m_programs[programIndex]->rt->recordWords,
			binding.program->fits.front().plan.after.closures);
		return {};
	}

	uint32_t BrMaterialProgramTable::EnsureProgram(const MaterialProgramBinding& binding, std::string& error, const ::materials::OverlaySourceSet* compose) {
		// One table entry per generated program: the runtime registers it, writing its file and archive copy and joining its
		// displacement case to the dispatch (stage 4c2); the host's side by the same index.
		const std::string fileKey = binding.source.fileName;
		if (const uint32_t found = m_runtime.Find(fileKey); found != ::materials::kNoProgram) return found;
		const auto registration = m_runtime.Register({ binding.material, binding.program, binding.instance, binding.source }, BrMaterialProgramSources());
		if (registration.program == ::materials::kNoProgram) {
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
		for (const auto& [level, message] : registration.notes) ModuleLog(level, message);
		const uint32_t programIndex = registration.program;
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
			if (compose) AppendOverlayDefines(registry.defines[programIndex], &binding.source, *compose);
			if (registry.hostEvaluationDebug.size() <= programIndex) registry.hostEvaluationDebug.resize(programIndex + 1u, false);
			registry.hostEvaluationDebug[programIndex] = binding.hostEvaluationDebug;
			// The proxy's bins also serve rows bound to programs whose geometry variant is not live yet: they read the row's
			// proxy instance (materials_program_pixel.hlsli; Materials_Cutover.md stage 14b).
			if (&binding == BrMaterialProxyProgram()) registry.defines[programIndex].push_back({ L"MATERIALS_PROGRAM_PROXY", L"1" });
		}
		// Forward/AVBOIT (stages 6 and 6c): a blended program without displacement runs its kernel in AVBOIT's pixel shaders, in
		// buckets keyed by its slot and the skinned bit. The defines are the bin's, with the forward host in place of the
		// evaluation entry.
		program->forward.eligible = binding.program->alphaMode == slab::mg::AlphaMode::Blend && program->DisplacementCase() == 0u &&
			programIndex + 1u <= kMaterialRasterMaxForwardProgramSlot;
		program->hostEvaluationDebug = binding.hostEvaluationDebug;
		// Forward/AVBOIT does not compose (W24), nor does the proxy (its rows are waiting for their program).
		program->noCompose = binding.program->alphaMode == slab::mg::AlphaMode::Blend || &binding == BrMaterialProxyProgram();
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
		program->coverage.eligible = BrMaterialProgramHasCoverageBuckets(*binding.program, program->DisplacementCase()) &&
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
		m_programs.push_back(std::move(program));
		return programIndex;
	}

	bool BrMaterialProgramTable::Composing(uint32_t materialRow) const { return m_composeRows.contains(materialRow); }

	std::string BrMaterialProgramTable::RowComposeKey(uint32_t materialRow) const {
		// std::map keeps the names sorted, so a set of sources has one key.
		std::string key;
		if (const auto found = m_composeRows.find(materialRow); found != m_composeRows.end()) {
			for (const auto& [source, objects] : found->second) {
				if (!key.empty()) key += '\n';
				key += source;
			}
		}
		return key;
	}

	uint32_t BrMaterialProgramTable::EnsureLiveBase(uint32_t base) {
		if (base >= m_programs.size() || !m_programs[base]->retired) return base;
		// A retired base (its rows all composed for its idle commits): a new entry from the same source.
		const ::materials::ProgramSource& source = m_runtime.Program(base).source;
		MaterialProgramBinding binding;
		binding.material = source.material;
		binding.program = source.program;
		binding.instance = source.instance;
		binding.source = source.source;
		binding.hostEvaluationDebug = m_programs[base]->hostEvaluationDebug;
		std::string error;
		const uint32_t index = EnsureProgram(binding, error);
		if (index == UINT32_MAX) {
			spdlog::error("Material programs: {} cannot be registered again: {}", m_programs[base]->rt->name, error);
			return base;
		}
		return index;
	}

	uint32_t BrMaterialProgramTable::EnsureComposeVariant(uint32_t base, const std::string& key) {
		if (base >= m_programs.size() || key.empty()) return base;
		Program& b = *m_programs[base];
		if (b.noCompose || b.composeBase != UINT32_MAX || b.retired) return base;
		if (const auto found = b.composeVariants.find(key); found != b.composeVariants.end() && !m_programs[found->second]->retired) return found->second;
		// The variant holds the sources its rows opt into, no others (W45): its dispatch and its overlay plans are theirs.
		const auto registered = OverlaySourceSnapshot();
		if (!registered) return base;
		const ::materials::OverlaySourceSet sources = OverlaySourceSubset(*registered, key);
		if (sources.Empty()) return base;
		const ::materials::ProgramSource& source = b.rt->source;
		const auto program = slab::mg::ComposeProgram(*source.program, sources.Shapes());
		if (!program) return base;
		MaterialProgramBinding binding;
		binding.material = source.material;
		binding.program = program;
		binding.instance = source.instance;
		binding.instance.program = program->hash;
		binding.source = slab::mg::GenerateProgramHlsl(*program, ContentProgramProviders());
		binding.hostEvaluationDebug = b.hostEvaluationDebug;
		if (!binding.source.ok) {
			spdlog::error("Material programs: the compose variant of {} was not generated; its rows do not compose", b.rt->name);
			return base;
		}
		std::string error;
		const uint32_t variant = EnsureProgram(binding, error, &sources);
		if (variant == UINT32_MAX) {
			spdlog::error("Material programs: the compose variant of {} has no entry ({}); its rows do not compose", b.rt->name, error);
			return base;
		}
		// EnsureProgram may have grown m_programs: the entries themselves do not move.
		m_programs[variant]->composeBase = base;
		m_programs[variant]->composeKey = key;
		b.composeVariants[key] = variant;
		std::string names = key;
		std::ranges::replace(names, '\n', ',');
		spdlog::info("Material programs: {} composes as {} ({} closures, {} record words after the fit; the program {} closures) for its "
			"opted-in rows (sources {})", b.rt->name, m_programs[variant]->rt->name, m_programs[variant]->rt->closures, m_programs[variant]->rt->recordWords,
			b.rt->closures, names);
		return variant;
	}

	uint32_t BrMaterialProgramTable::ComposeTarget(uint32_t materialRow, uint32_t program) {
		return Composing(materialRow) ? EnsureComposeVariant(program, RowComposeKey(materialRow)) : program;
	}

	void BrMaterialProgramTable::RetargetRow(uint32_t materialRow) {
		// The row's newest binding: its newest pending one (BindRow's or a scripted Bind's), else its live one, else its target
		// (not the proxy's). A scripted binding does not replace the row's content target (m_rowInstances), so the target is the
		// newest only when nothing else is.
		uint32_t program = UINT32_MAX;
		uint32_t instanceRow = UINT32_MAX;
		for (const PendingBinding& pending : m_pending) {
			if (std::ranges::find(pending.materialRows, materialRow) != pending.materialRows.end()) {
				program = pending.program;
				instanceRow = pending.instanceRow;
			}
		}
		if (program == UINT32_MAX) {
			if (const auto live = m_liveRows.find(materialRow); live != m_liveRows.end()) {
				program = m_runtime.ProgramOf(live->second);
				instanceRow = live->second;
			}
		}
		const auto target = m_rowInstances.find(materialRow);
		if (program == UINT32_MAX && target != m_rowInstances.end()) {
			program = target->second.program;
			instanceRow = target->second.instanceRow;
		}
		const bool fromTarget = target != m_rowInstances.end() && target->second.instanceRow == instanceRow;
		if (program == UINT32_MAX || program >= m_programs.size() || program == m_proxyProgram) return;
		const uint32_t base = EnsureLiveBase(m_programs[program]->composeBase != UINT32_MAX ? m_programs[program]->composeBase : program);
		const uint32_t desired = ComposeTarget(materialRow, base);
		if (desired == program) return;
		// A family program's live row may run on a parent with a family instance: the copy is of the row's own instance either way.
		const uint32_t copy = m_runtime.CopyInstance(instanceRow, desired);
		if (m_displacementBounds.size() <= copy) {
			m_displacementBounds.resize(copy + 1u, 0.0f);
			m_displacementTerrainScale.resize(copy + 1u, false);
		}
		if (instanceRow < m_displacementBounds.size()) {
			m_displacementBounds[copy] = m_displacementBounds[instanceRow];
			m_displacementTerrainScale[copy] = m_displacementTerrainScale[instanceRow];
		}
		DropPendingRow(materialRow);
		if (fromTarget) {
			ReleaseInstanceUse(target->second.instanceRow);
			target->second = { desired, copy };
			AddInstanceUse(copy);
		}
		AddInstanceUse(copy); // the pending binding's
		m_pending.push_back({ desired, copy, { materialRow } });
		m_dirty = true;
	}

	std::string BrMaterialProgramTable::BindRow(const MaterialProgramBinding& binding, uint32_t materialRow, const ::materials::ResolveProgramTexture& resolve,
		const slab::mg::Instance* proxy) {
		if (!binding.program || !binding.source.ok) return "the program did not compile or generate";
		if (!binding.program->fitted || binding.program->fits.empty()) return "the program has no fit plans (the kernel needs them)";
		std::string error;
		uint32_t programIndex = EnsureProgram(binding, error);
		if (programIndex == UINT32_MAX) return error;
		// A row whose objects opted into an overlay source binds to the program's compose variant (OP7.4), with the instance in
		// the variant's identity (the same layout).
		slab::mg::Instance composed;
		const slab::mg::Instance* instance = &binding.instance;
		if (const uint32_t variant = ComposeTarget(materialRow, programIndex); variant != programIndex) {
			composed = binding.instance;
			composed.program = m_programs[variant]->rt->source.program->hash;
			instance = &composed;
			programIndex = variant;
		}
		// Every stream the program reads counts as present: the host returns each stream's default where a mesh lacks it.
		const std::vector<std::string>& streams = binding.source.streams;
		try {
			if (const auto found = m_rowInstances.find(materialRow); found != m_rowInstances.end() && found->second.program == programIndex) {
				// The runtime refreshes the instance's family data with it.
				m_runtime.ReplaceInstance(found->second.instanceRow, programIndex, *instance, streams, resolve);
				SetDisplacementBound(found->second.instanceRow, binding);
				// A row live on a family parent repacks its instance there too (stage 5d).
				if (m_runtime.HasFamilyData(found->second.instanceRow) && !binding.instance.familyBlock.empty()) {
					if (const auto live = m_liveRows.find(materialRow); live != m_liveRows.end()) {
						const uint32_t liveProgram = m_runtime.ProgramOf(live->second);
						if (liveProgram != programIndex && liveProgram != m_proxyProgram)
							m_runtime.ReplaceWithFamilyInstance(live->second, liveProgram, found->second.instanceRow);
					}
				}
				// Its proxy instance too (the path tracer's fallback, stage 9).
				if (proxy && m_proxyProgram != UINT32_MAX) {
					if (const auto proxyRow = m_rowProxies.find(materialRow); proxyRow != m_rowProxies.end()) {
						const MaterialProgramBinding& proxyBinding = *BrMaterialProxyProgram();
						m_runtime.ReplaceInstance(proxyRow->second, m_proxyProgram, *proxy, proxyBinding.source.streams,
							resolve);
					}
				}
				m_dirty = true;
				return {};
			}
			const uint32_t instanceRow = AddInstance(programIndex, binding, streams, resolve, instance);
			DropPendingRow(materialRow);
			// The row's target: its own use, and the pending binding's. The live binding (if any) keeps its instance until the new
			// one goes live.
			if (const auto old = m_rowInstances.find(materialRow); old != m_rowInstances.end()) ReleaseInstanceUse(old->second.instanceRow);
			m_rowInstances[materialRow] = { programIndex, instanceRow };
			AddInstanceUse(instanceRow);
			AddInstanceUse(instanceRow);
			m_pending.push_back({ programIndex, instanceRow, { materialRow } });
			ReportDisplacementTextures(instanceRow);
			// Its family data, for running on a parent (stage 5d), is the instance's: the runtime kept it, the textures resolved now.
			if (IsVoxelGeometryRow(materialRow)) WantVoxelVariant(programIndex);
			// Until it goes live, a row with no live binding renders through the proxy (stage 5c); a live row keeps its program.
			// The row keeps its proxy instance while bound: the path tracer's fallback (stage 9).
			EnsureProxyProgram();
			if (proxy && m_proxyProgram != UINT32_MAX) {
				MaterialProgramBinding proxyBinding = *BrMaterialProxyProgram();
				proxyBinding.instance = *proxy;
				ReleaseRowProxy(materialRow);
				const uint32_t proxyRow = AddInstance(m_proxyProgram, proxyBinding, proxyBinding.source.streams, resolve);
				AddInstanceUse(proxyRow);
				m_rowProxies[materialRow] = proxyRow;
				// A row live on the proxy (its offer's default instance, stage 14b) takes the new instance at once.
				if (const auto live = m_liveRows.find(materialRow); live != m_liveRows.end() && live->second < m_runtime.Instances().Rows().size()
					&& m_runtime.Instances().Rows()[live->second].program == m_proxyProgram)
					MoveLiveRow(materialRow, proxyRow, m_proxyProgram);
			}
		} catch (const std::exception& e) {
			return e.what();
		}
		m_dirty = true;
		return {};
	}

	uint32_t BrMaterialProgramTable::AddInstance(uint32_t programIndex, const MaterialProgramBinding& binding,
		const std::vector<std::string>& streams, const ::materials::ResolveProgramTexture& resolve, const slab::mg::Instance* instance) {
		const uint32_t instanceRow = m_runtime.AddInstance(programIndex, instance ? *instance : binding.instance, streams, resolve);
		SetDisplacementBound(instanceRow, binding);
		return instanceRow;
	}

	void BrMaterialProgramTable::SetDisplacementBound(uint32_t instanceRow, const MaterialProgramBinding& binding) {
		if (m_displacementBounds.size() <= instanceRow) {
			m_displacementBounds.resize(instanceRow + 1u, 0.0f);
			m_displacementTerrainScale.resize(instanceRow + 1u, false);
		}
		const float bound = binding.displacementBound;
		m_displacementBounds[instanceRow] = std::isfinite(bound) ? std::abs(bound) : 0.0f;
		m_displacementTerrainScale[instanceRow] = binding.displacementScale == MaterialDisplacementScale::Terrain;
	}

	void BrMaterialProgramTable::AddInstanceUse(uint32_t instanceRow) { m_runtime.Retain(instanceRow); }

	void BrMaterialProgramTable::ReleaseInstanceUse(uint32_t instanceRow) {
		if (m_runtime.Uses(instanceRow) == 0u) {
			spdlog::error("Material programs: instance row {} released more often than used", instanceRow);
			return;
		}
		m_runtime.Release(instanceRow);
	}

	void BrMaterialProgramTable::DropPendingRow(uint32_t materialRow) {
		for (auto it = m_pending.begin(); it != m_pending.end();) {
			std::erase(it->materialRows, materialRow);
			if (it->materialRows.empty()) {
				ReleaseInstanceUse(it->instanceRow);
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

	void BrMaterialProgramTable::BindRowToProxy(uint32_t materialRow, const slab::mg::Instance& proxy, const ::materials::ResolveProgramTexture& resolve) {
		EnsureProxyProgram();
		// A row live on the proxy (the default instance it got at its offer) moves to the new instance without a gap.
		const auto live = m_liveRows.find(materialRow);
		const bool liveOnProxy = m_proxyProgram != UINT32_MAX && live != m_liveRows.end() && live->second < m_runtime.Instances().Rows().size()
			&& m_runtime.Instances().Rows()[live->second].program == m_proxyProgram;
		if (liveOnProxy) {
			DropPendingRow(materialRow);
			ReleaseRowProxy(materialRow);
			if (const auto target = m_rowInstances.find(materialRow); target != m_rowInstances.end()) {
				ReleaseInstanceUse(target->second.instanceRow);
				m_rowInstances.erase(target);
			}
		} else {
			UnbindRow(materialRow);
		}
		if (m_proxyProgram == UINT32_MAX) return;
		MaterialProgramBinding proxyBinding = *BrMaterialProxyProgram();
		proxyBinding.instance = proxy;
		const uint32_t proxyRow = AddInstance(m_proxyProgram, proxyBinding, proxyBinding.source.streams, resolve);
		AddInstanceUse(proxyRow);
		// Made live by the commit's waiting-row pass once the proxy is published, like a row waiting for its program.
		m_rowProxies[materialRow] = proxyRow;
		if (liveOnProxy) MoveLiveRow(materialRow, proxyRow, m_proxyProgram);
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
		SetRowRasterKeys(materialRow, std::nullopt);
		DropPendingRow(materialRow);
		ReleaseRowProxy(materialRow);
		if (const auto target = m_rowInstances.find(materialRow); target != m_rowInstances.end()) {
			ReleaseInstanceUse(target->second.instanceRow);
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

	BrMaterialProgramTable::Stats BrMaterialProgramTable::GetStats() const {
		Stats stats;
		const ::materials::ProgramRuntimeStats runtime = m_runtime.Stats();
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
		for (const auto& [row, instanceRow] : m_liveRows) {
			const uint32_t program = m_runtime.Instances().Rows()[instanceRow].program;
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
		// New programs: their bins, their records' size, their pipelines.
		for (auto& program : m_programs) {
			if (program->retired) continue;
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
		}
		// A displacing program's Reyes variant is made when it is bound (D1), not on demand: a displaced material is a Reyes one.
		for (auto& program : m_programs) {
			if (!program->retired && program->DisplacementCase() != 0u) program->geometryVariants[0].wanted = true;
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
			if (program->retired) continue;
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
				for (const auto& [row, proxyRow] : m_rowProxies) {
					if (m_liveRows.contains(row)) continue;
					const auto target = m_rowInstances.find(row);
					if (target != m_rowInstances.end() && m_runtime.HasFamilyData(target->second.instanceRow)) {
						const uint32_t parent = m_runtime.FindFamilyParent(target->second.program, [this](uint32_t q) { return ProgramLive(q); });
						if (parent != ::materials::kNoProgram) {
							if (const auto instanceRow = m_runtime.AddFamilyInstance(parent, target->second.instanceRow)) {
								MoveLiveRow(row, *instanceRow, parent);
								++onParents;
								continue;
							}
						}
					}
					if (!proxyReady) continue;
					if (2u * row + 1u >= m_bindingWords.size()) m_bindingWords.resize(2u * row + 2u, 0u);
					m_bindingWords[2u * row] = proxyRow + 1u;
					m_bindingWords[2u * row + 1u] = proxy.bin;
					AddInstanceUse(proxyRow);
					m_liveRows[row] = proxyRow;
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
		// Bindings whose program is built and whose bin the published state lists. BR_TEST_PROGRAM_LIVE_DELAY_COMMITS holds each
		// for that many commits first (the proxy's image check).
		static const uint32_t liveDelay = [] {
			char* value = nullptr;
			size_t length = 0;
			uint32_t commits = 0;
			if (_dupenv_s(&value, &length, "BR_TEST_PROGRAM_LIVE_DELAY_COMMITS") == 0 && value != nullptr) commits = static_cast<uint32_t>(std::strtoul(value, nullptr, 10));
			free(value);
			return commits;
		}();
		for (auto it = m_pending.begin(); it != m_pending.end();) {
			const Program& program = *m_programs[it->program];
			if (it->program == m_proxyProgram || !program.pipeline.Ready() || !published(program.key)
				|| it->commits++ < liveDelay) {
				++it;
				continue;
			}
			for (const uint32_t row : it->materialRows) {
				if (2u * row + 1u >= m_bindingWords.size()) m_bindingWords.resize(2u * row + 2u, 0u);
				m_bindingWords[2u * row] = it->instanceRow + 1u;
				m_bindingWords[2u * row + 1u] = program.bin;
				// The row's live binding holds a use; the one it replaces gives its use back.
				AddInstanceUse(it->instanceRow);
				if (const auto live = m_liveRows.find(row); live != m_liveRows.end()) ReleaseInstanceUse(live->second);
				m_liveRows[row] = it->instanceRow;
			}
			if (!program.live) spdlog::info("Material programs: {} live in bin {}", program.rt->name, program.bin);
			m_programs[it->program]->live = true;
			// Its streamed textures hold their bootstrap mip until a footprint reaches streaming: readiness waits for it (D12).
			m_footprintFeedback.NoteLive(it->instanceRow, m_runtime);
			ReportDisplacementTextures(it->instanceRow);
			ReleaseInstanceUse(it->instanceRow); // the pending binding's
			it = m_pending.erase(it);
			m_dirty = true;
		}
		// Coalescing (stage 5d): the last pixel counts read back, and the rows of coalesced programs moved to their parents.
		Coalesce();
		// Forward/AVBOIT (stage 6): blended programs' buckets.
		CommitForwardBuckets(buckets);
		// Programmable coverage (OP6.3b): masked programs' coverage buckets.
		CommitCoverageBuckets(buckets);
		// Program keys (OP6.5): rows whose program's raster flags differ from their material's.
		CommitKeyBuckets(buckets);
		// Whether a live program stores 4-closure pixels (the specular IBL's class 5 draw, stochastic's wide class).
		g_fourClosures.store(m_runtime.HasFourClosures([this](uint32_t q) { return ProgramLive(q); }), std::memory_order_release);
		PublishPathTracePrograms();
		PublishOverlayLayers();
		{
			const Stats stats = GetStats();
			std::scoped_lock lock(g_lastStatsMutex);
			g_lastStats = stats;
		}
		Upload();

		// The pool: grown to the demand of the last frame read back (the module's policy: Materials/ProgramFeedback.h).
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
		m_recordPoolGrowth.Tick(ReadbackRequest(m_module->ProgramResolver(::materials::ProgramBuffer::RecordCursor)));

		// Coalescing (stage 5d): the next pixel count readback is 8 commits on.
		++m_commitsSincePixelReadback;
		if (m_commitsSincePixelReadback >= 16u) m_pixelReadback->inFlight.store(false, std::memory_order_release);
		if (m_commitsSincePixelReadback >= 8u) RequestPixelCountReadback();

		// Footprint feedback: what the last readback found goes to the sink; the next readback is 8 commits on. The readback sets
		// the words back to empty in the submission that copies them, so the next one holds only what was evaluated after it, and
		// the reset posts no version: a new version changes the frames' binding and re-records kept batches (OP6b.2c2). One not
		// answered in 16 commits is asked again (an answer normally takes 3 or 4): the first request after a graph rebuild can
		// wait seconds for its answer, and new rows' textures stay at their bootstrap mip until one comes (D12). A late answer is
		// still used.
		m_footprintFeedback.Take(m_runtime, m_footprintSink);
		m_footprintFeedback.Tick(m_footprintSink ? ReadbackRequest(m_module->ProgramResolver(::materials::ProgramBuffer::Footprints), slab::mg::kFootprintNone)
												 : ::materials::WordsReadback::Request{});
	}

	void BrMaterialProgramTable::ReportDisplacementTextures(uint32_t instanceRow) {
		// The dicer evaluates displacement at points with zero gradients (clodProgramDisplacement.hlsli), so it reads the top mip of
		// the height's resident window. Until a footprint arrives that window is the bootstrap mip, and the surface dices flat
		// (Materials_Cutover.md D13). The program's displacement slice's textures are asked for at their finest now. The readback's
		// footprints take over at the next policy ticks, and the window comes down to the screen's demand after streaming's
		// downgrade wait.
		if (!m_footprintSink) return;
		if (const auto reports = m_runtime.DisplacementTextures(instanceRow); !reports.empty()) m_footprintSink(reports);
	}

	::materials::WordsReadback::Request BrMaterialProgramTable::ReadbackRequest(const std::shared_ptr<org::IResourceResolver>& resolver,
		std::optional<uint32_t> fillAfter) const {
		return [resolver, fillAfter](::materials::WordsReadback::Answer answer) {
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
		m_module->PostFootprints(m_footprintFeedback.Words(), slab::mg::kFootprintNone);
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
			if (program->retired || !program->forward.eligible) continue;
			for (uint32_t key = 0; key < program->forward.buckets.size(); ++key) {
				auto& forward = program->forward.buckets[key];
				// The bucket at the program's first commit (the skinned one once skinned geometry is drawn), so its pipelines build
				// while the program's bin does.
				if (!forward.acquired) {
					if (key == 1u && !m_skinnedGeometry) continue;
					buckets.acquireBucket(forward.flags);
					forward.acquired = true;
				}
				if (!forward.occupancy) forward.occupancy = clod::CLodRequestHardwareRasterPipeline(CLodRasterOutputKind::AVBOITOccupancy, forward.flags, false, false);
				if (!forward.capture) forward.capture = clod::CLodRequestHardwareRasterPipeline(CLodRasterOutputKind::AVBOIT, forward.flags, false, false);
				// Every flag set's shading pipeline at once (the preprocess compiled them all), so a settings change finds its pipeline
				// built and the bucket stays on the program.
				size_t current = sets.size();
				for (size_t set = 0; set < sets.size(); ++set) {
					if (!forward.shading[set]) {
						forward.shading[set] = clod::CLodRequestHardwareRasterPipeline(CLodRasterOutputKind::AVBOITShading, forward.flags, false, false, sets[set]);
					}
					if (!forward.deepVisibility[set]) {
						forward.deepVisibility[set] = clod::CLodRequestHardwareRasterPipeline(CLodRasterOutputKind::DeepVisibility, forward.flags, false, false, sets[set]);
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
			if (program->retired || !program->coverage.eligible) continue;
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
						coverage.visibility[singleView] = clod::CLodRequestHardwareRasterPipeline(CLodRasterOutputKind::VisibilityBuffer,
							coverage.flags, false, singleView != 0u);
					}
				}
				if (!coverage.shadow) coverage.shadow = clod::CLodRequestHardwareRasterPipeline(CLodRasterOutputKind::VirtualShadow, coverage.flags, false, false);
				if (!coverage.software) coverage.software = clod::CLodRequestSoftwareRasterPipeline(coverage.flags, CLodRasterOutputKind::VisibilityBuffer);
				if (!coverage.softwareShadow) coverage.softwareShadow = clod::CLodRequestSoftwareRasterPipeline(coverage.flags, CLodRasterOutputKind::VirtualShadow);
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
					key.visibility[singleView] = clod::CLodRequestHardwareRasterPipeline(CLodRasterOutputKind::VisibilityBuffer, flags, false, singleView != 0u);
			}
			if (!key.shadow) key.shadow = clod::CLodRequestHardwareRasterPipeline(CLodRasterOutputKind::VirtualShadow, flags, false, false);
			if (!key.software) key.software = clod::CLodRequestSoftwareRasterPipeline(flags, CLodRasterOutputKind::VisibilityBuffer);
			if (!key.softwareShadow) key.softwareShadow = clod::CLodRequestSoftwareRasterPipeline(flags, CLodRasterOutputKind::VirtualShadow);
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

	void BrMaterialProgramTable::MoveLiveRow(uint32_t materialRow, uint32_t instanceRow, uint32_t program) {
		if (2u * materialRow + 1u >= m_bindingWords.size()) m_bindingWords.resize(2u * materialRow + 2u, 0u);
		m_bindingWords[2u * materialRow] = instanceRow + 1u;
		m_bindingWords[2u * materialRow + 1u] = m_programs[program]->bin;
		AddInstanceUse(instanceRow);
		if (const auto live = m_liveRows.find(materialRow); live != m_liveRows.end()) ReleaseInstanceUse(live->second);
		m_liveRows[materialRow] = instanceRow;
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
		// The hit classification's counts with them (W40); a graph without ray traced reflections leaves them zero.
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
		// Coalescing's pixel threshold (Materials_Overhaul_Census.md: 8,192, about 0.4% of 1080p); 0 turns coalescing off.
		uint32_t CoalescePixels() {
			static const uint32_t pixels = [] {
				char* value = nullptr;
				size_t length = 0;
				uint32_t result = 8192u;
				if (_dupenv_s(&value, &length, "BR_MATERIAL_COALESCE_PIXELS") == 0 && value != nullptr) result = static_cast<uint32_t>(std::strtoul(value, nullptr, 10));
				free(value);
				return result;
			}();
			return pixels;
		}
		bool CoalesceAllForTest() {
			static const bool all = [] {
				char* value = nullptr;
				size_t length = 0;
				const bool set = _dupenv_s(&value, &length, "BR_TEST_COALESCE_ALL") == 0 && value != nullptr && value[0] == '1';
				free(value);
				return set;
			}();
			return all;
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
			for (const auto& variant : program.geometryVariants) {
				const uint32_t pixels = pixelsOf(variant.bin);
				programPixels[p] += variant.bin != UINT32_MAX ? pixels : 0u;
				programBinsWithPixels += variant.bin != UINT32_MAX && pixels != 0u ? 1u : 0u;
			}
		}
		// The runtime decides (ProgramRuntime::Coalesce); here a parent must have its geometry variants live where the child's are.
		const auto made = m_runtime.Coalesce(programPixels, { .pixels = CoalescePixels(), .all = CoalesceAllForTest() },
			[this](uint32_t q) { return ProgramLive(q); }, [this](uint32_t parent, uint32_t child) { return CoversVariants(parent, child); });
		for (const auto& c : made) {
			spdlog::info("Material programs: {} ({} pixels) coalesced into {} ({} pixels)", m_programs[c.program]->rt->name, c.pixels,
				m_programs[c.parent]->rt->name, c.parentPixels);
		}
		// The live rows of coalesced programs move to their parents, each on an instance from its target's family data.
		std::vector<uint32_t> rows;
		for (const auto& [row, instanceRow] : m_liveRows) {
			const uint32_t program = m_runtime.ProgramOf(instanceRow);
			if (program < m_programs.size() && m_programs[program]->rt->coalescedInto != ::materials::kNoProgram) rows.push_back(row);
		}
		uint32_t moved = 0;
		for (const uint32_t row : rows) {
			const uint32_t program = m_runtime.ProgramOf(m_liveRows[row]);
			const auto target = m_rowInstances.find(row);
			if (target == m_rowInstances.end() || target->second.program != program) continue;
			const uint32_t parent = m_programs[program]->rt->coalescedInto;
			const auto instanceRow = m_runtime.AddFamilyInstance(parent, target->second.instanceRow);
			if (!instanceRow) continue;
			MoveLiveRow(row, *instanceRow, parent);
			++moved;
		}
		// What the bins hold (P1): bins with pixels, program bins among them, near-empty ones; logged on change.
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
					program.rt->coalescedInto != ::materials::kNoProgram ? " -> " + m_programs[program.rt->coalescedInto]->rt->name : std::string());
			}
		}
	}

	void BrMaterialProgramTable::PublishPathTracePrograms() {
		std::vector<uint32_t> key;
		for (uint32_t index = 0; index < m_programs.size(); ++index) {
			if (!m_programs[index]->retired) key.push_back(index);
		}
		if (key == m_pathTraceProgramKey) return;
		m_pathTraceProgramKey = key;
		auto set = std::make_shared<BrMaterialPathTracePrograms>();
		for (const uint32_t index : key) {
			BrMaterialPathTraceProgram program;
			program.index = index;
			program.defines = BrMaterialProgramDefines(m_programs[index]->key);
			program.proxy = index == m_proxyProgram;
			if (!program.defines.empty()) set->programs.push_back(std::move(program));
		}
		std::scoped_lock lock(g_pathTraceProgramsMutex);
		set->revision = g_pathTracePrograms->revision + 1u;
		g_pathTracePrograms = std::move(set);
	}

	void BrMaterialProgramTable::Upload() {
		if (!m_dirty) return;
		m_dirty = false;
		// Every image of the group is built and posted (BrMaterialPrograms.h): the service keeps the versions whose bytes did not
		// change.
		const uint32_t rows = static_cast<uint32_t>(m_bindingWords.size() / 2u);
		std::vector<BindingEntry> entries(std::max<size_t>(rows, 1024u));
		std::vector<DisplacementEntry> displacement(entries.size());
		std::vector<ForwardBucketEntry> forwardBuckets(entries.size());
		std::vector<CoverageEntry> coverageEntries(entries.size());
		std::vector<uint32_t> rayHitBins(entries.size(), UINT32_MAX);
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
				// binding's bound, so no displacing pass reads the material row for a program's displacement. A slice that reads
				// no UV set names set 0: CLod's patches take a UV set whatever the slice reads (Materials_Cutover.md W33). Bit 31
				// of the word: the binding's scale is the terrain one (kMaterialDisplacementTerrainScale, OP7.3).
				const uint32_t caseId = m_programs[programIndex]->DisplacementCase();
				if (caseId != 0u && variants[0].live && std::ranges::binary_search(activeCases, caseId)) {
					const uint32_t instanceRow = entry.instance - 1u;
					const uint32_t sliceUvSet = m_programs[programIndex]->rt->source.source.displacementUvSet;
					const bool terrainScale = instanceRow < m_displacementTerrainScale.size() && m_displacementTerrainScale[instanceRow];
					displacement[row] = { caseId, instanceRow,
						(sliceUvSet != slab::mg::kInvalid ? sliceUvSet : 0u) | (terrainScale ? kMaterialDisplacementTerrainScale : 0u),
						instanceRow < m_displacementBounds.size() ? m_displacementBounds[instanceRow] : 0.0f };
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
		}
		uint32_t proxyRows = 1024u;
		for (const auto& [row, proxyRow] : m_rowProxies) proxyRows = (std::max)(proxyRows, row + 1u);
		std::vector<uint32_t> proxies(proxyRows, 0u);
		for (const auto& [row, proxyRow] : m_rowProxies) proxies[row] = proxyRow + 1u;
		// The record words of the bins this table holds (the runtime's, from program metadata).
		{
			std::vector<::materials::ProgramRuntime::BinProgram> bins;
			for (uint32_t index = 0; index < m_programs.size(); ++index) {
				const Program& program = *m_programs[index];
				if (program.retired) continue;
				if (program.bin != UINT32_MAX) bins.push_back({ program.bin, index });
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
		std::vector<RowRecord> records(std::max(entries.size(), proxies.size()));
		for (size_t row = 0; row < records.size(); ++row) {
			RowRecord& record = records[row];
			if (row < entries.size()) {
				record.binding = entries[row];
				record.rayHitBin = rayHitBins[row];
				record.displacement = displacement[row];
				record.forwardBuckets = forwardBuckets[row];
				record.coverage = coverageEntries[row];
			}
			if (row < proxies.size()) record.proxyRow = proxies[row];
		}
		// The runtime's storage, the record words and the table's families, in one group post (the module's).
		GiveDynamicValues();
		::materials::ProgramStorage storage;
		m_runtime.BuildStorage(storage);
		::materials::Module::Intents intents;
		intents.emplace_back(m_hostFamilies[kRowRecords], ImageIntent(records));
		intents.emplace_back(m_hostFamilies[kBucketFlags], ImageIntent(bucketFlags));
		m_module->PostProgramStorage(storage, m_binRecordWords, std::move(intents));
		++m_storagePosts;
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
		m_dirty = true;
	}

	bool BrMaterialProgramTable::SetInstanceOverlay(uint64_t objectId, const ::materials::OverlayBinding* binding, std::span<const uint32_t> materialRows) {
		if (binding && !MaterialOverlaySources()->Find(binding->source)) return false;
		m_runtime.SetObjectOverlay(objectId, binding ? ::materials::PackOverlayRecord(*binding) : std::vector<std::array<uint32_t, 4>>{});
		// The rows the object draws compose while any object drawing them opts in (OP7.4): they move to their programs' compose
		// variants for the sources their objects opt into (OP7.5, W45), and back when the last opts out.
		std::vector<uint32_t> changed;
		if (const auto previous = m_objectOverlayRows.find(objectId); previous != m_objectOverlayRows.end()) {
			for (const uint32_t row : previous->second.rows) {
				if (const auto sources = m_composeRows.find(row); sources != m_composeRows.end()) {
					if (const auto count = sources->second.find(previous->second.source); count != sources->second.end() && --count->second == 0u)
						sources->second.erase(count);
					if (sources->second.empty()) m_composeRows.erase(sources);
				}
				changed.push_back(row);
			}
			m_objectOverlayRows.erase(previous);
		}
		if (binding) {
			std::vector<uint32_t> rows(materialRows.begin(), materialRows.end());
			std::ranges::sort(rows);
			rows.erase(std::unique(rows.begin(), rows.end()), rows.end());
			for (const uint32_t row : rows) {
				++m_composeRows[row][binding->source];
				changed.push_back(row);
			}
			m_objectOverlayRows[objectId] = { binding->source, std::move(rows) };
		}
		std::ranges::sort(changed);
		changed.erase(std::unique(changed.begin(), changed.end()), changed.end());
		for (const uint32_t row : changed) RetargetRow(row);
		m_dirty = true;
		return true;
	}

	std::string BrMaterialProgramTable::SetOverlayLayer(uint64_t id, const MaterialProgramBinding* binding, const MaterialOverlayLayer& layer) {
		const auto remove = [&] {
			if (const auto found = m_overlayLayers.find(id); found != m_overlayLayers.end()) {
				ReleaseInstanceUse(found->second.instanceRow);
				m_overlayLayers.erase(found);
			}
		};
		if (!binding) {
			remove();
			m_dirty = true;
			return {};
		}
		if (!binding->program || !binding->source.ok) return "the program did not compile or generate";
		if (!binding->program->fitted || binding->program->fits.empty()) return "the program has no fit plans (the kernel needs them)";
		std::string error;
		const uint32_t programIndex = EnsureProgram(*binding, error);
		if (programIndex == UINT32_MAX) return error;
		// The fixture textures, as Bind's.
		const auto resolve = [](uint32_t, const slab::mg::RoleBinding& role) {
			::materials::ProgramTextureBinding t;
			t.descriptorIndex = kProceduralTexture | (Fnv32(role.file) % 997u + 1u);
			t.samplerIndex = AddressMode(role.uaddressmode) | (AddressMode(role.vaddressmode) << 4u);
			return t;
		};
		uint32_t instanceRow = 0;
		try {
			instanceRow = AddInstance(programIndex, *binding, binding->source.streams, resolve);
		} catch (const std::exception& e) {
			return e.what();
		}
		AddInstanceUse(instanceRow); // the layer's
		remove();
		m_overlayLayers[id] = { programIndex, instanceRow, layer, 0u };
		m_dirty = true;
		spdlog::info("Material programs: overlay layer {} is {} (program {}, instance row {}, {}, weight {})", id, m_programs[programIndex]->rt->name,
			programIndex, instanceRow, layer.op == 0u ? "MixOver" : "LayerOver", layer.weight);
		return {};
	}

	void BrMaterialProgramTable::PublishOverlayLayers() {
		// A layer is published once the storage holding its instance has had kInstanceGraceCommits commits to reach the frames.
		auto layers = std::make_shared<std::vector<::materials::evaluation::OverlayLayer>>();
		for (auto& [id, entry] : m_overlayLayers) {
			if (entry.commits < kInstanceGraceCommits) {
				++entry.commits;
				continue;
			}
			if (entry.program >= m_programs.size() || m_programs[entry.program]->retired) continue;
			::materials::evaluation::OverlayLayer published;
			published.key = m_programs[entry.program]->key | kMaterialProgramOverlayLayer;
			published.worldToLayer = entry.layer.worldToLayer;
			published.instanceRow = entry.instanceRow;
			published.op = entry.layer.op;
			published.weight = entry.layer.weight;
			published.thickness = entry.layer.thickness;
			layers->push_back(published);
		}
		std::scoped_lock lock(g_overlayLayersMutex);
		if (*layers == *g_overlayLayers) return;
		spdlog::info("Material programs: {} screen overlay layer(s) published", layers->size());
		g_overlayLayersPresent.store(!layers->empty(), std::memory_order_release);
		g_overlayLayers = std::move(layers);
	}

	void BrMaterialProgramTable::GiveDynamicValues() {
		// The runtime packs the records; the table gives each instance row the dynamic values of the material row that binds it
		// (live, target or pending; the first such row when several share an instance).
		std::vector<std::pair<uint32_t, ::materials::ProgramRuntime::Values>> values;
		if (!m_dynamicValues.empty()) {
			std::unordered_set<uint32_t> seen;
			const auto give = [&](uint32_t materialRow, uint32_t instanceRow) {
				const auto found = m_dynamicValues.find(materialRow);
				if (found == m_dynamicValues.end() || !seen.insert(instanceRow).second) return;
				values.emplace_back(instanceRow, found->second);
			};
			for (const auto& [materialRow, instanceRow] : m_liveRows) give(materialRow, instanceRow);
			for (const auto& [materialRow, target] : m_rowInstances) give(materialRow, target.instanceRow);
			for (const PendingBinding& pending : m_pending) {
				for (uint32_t materialRow : pending.materialRows) give(materialRow, pending.instanceRow);
			}
		}
		m_runtime.SetDynamicValues(std::move(values));
	}

	const org::modules::ShaderInterface& BrProgramHostInterface() {
		static const org::modules::ShaderInterface programHost = [] {
			using org::modules::ShaderInterfaceAccess;
			org::modules::ShaderInterface made;
			made.id = std::string(::materials::kProgramHostInterface);
			made.include = "MaterialsHost/materials_program_host.hlsli";
			made.defines.emplace_back("MATERIALS_PROGRAM_HOST_FILE", "\"MaterialsHost/materials_program_host.hlsli\"");
			for (const std::string_view name : { program_res::RowRecords, program_res::Rows, program_res::Constants, program_res::Spans,
					 program_res::DynamicOffsets, program_res::Dynamic, program_res::InstanceRecords })
				made.resources.push_back({ .name = std::string(name), .access = ShaderInterfaceAccess::ShaderResource });
			// Footprint feedback (MATERIALS_PROGRAM_FOOTPRINTS), which texture streaming's requests come from.
			made.resources.push_back({ .name = std::string(program_res::Footprints), .access = ShaderInterfaceAccess::UnorderedAccess });
			return made;
		}();
		return programHost;
	}

	std::vector<org::modules::ShaderInterfaceResource> BrProgramHostPointResources() {
		std::vector<org::modules::ShaderInterfaceResource> resources = BrProgramHostInterface().resources;
		std::erase_if(resources, [](const org::modules::ShaderInterfaceResource& resource) {
			return resource.name == program_res::InstanceRecords || resource.name == program_res::Footprints;
		});
		return resources;
	}

	void RegisterBrMaterialsShaderInterfaces(org::modules::IShaderInterfaceService& service) {
		service.RegisterInterface(BrProgramHostInterface());
	}

} // namespace br::render
