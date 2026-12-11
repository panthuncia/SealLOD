#include "Integrations/Materials/Programs/BrMaterialPrograms.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <span>
#include <sstream>
#include <string>
#include <unordered_set>

#include <spdlog/spdlog.h>

#include <BasicRenderer/Assets/CachePaths.h>
#include <BasicRenderer/Diagnostics/ReadbackCaptures.h>
#include <Materials/MaterialDynamicRecord.h>
#include <Materials/MaterialEvaluation.h>
#include <Materials/MaterialProgramSources.h>
#include <Materials/Materials.h>
#include <Materials/SurfaceContract.h>
#include <SlabCore/MaterialLibrary.h>
#include <SlabCore/MaterialProviders.h>

#include "BasicRenderer/Extensions/VirtualGeometry/CLodRasterPipelines.h"
#include "BasicRenderer/Pipeline/PSOFlags.h"
#include "BasicRenderer/Pipeline/RasterBucketFlags.h"
#include "Integrations/Materials/Evaluation/BrMaterialEvaluation.h"
#include "Integrations/Materials/MaterialDescriptionGraph.h"
#include "Pipeline/ShaderCompilation/RendererShaderStore.h"
#include "Render/MemoryIntrospectionAPI.h"

namespace br::render {

	namespace {
		// The defines of each program bin's key, by the program's index (thread-safe: pipelines compile off the acceptance domain).
		struct ProgramDefinesRegistry {
			std::mutex mutex;
			std::vector<std::vector<org::modules::PipelineShaderDefine>> defines;
			// Forward/AVBOIT (stage 6): the forward bucket defines by forward slot - 1 (the program's index); empty: no forward slot.
			std::vector<std::vector<org::modules::PipelineShaderDefine>> forwardDefines;
		};
		ProgramDefinesRegistry& Registry() {
			static ProgramDefinesRegistry registry;
			return registry;
		}
		std::atomic<uint32_t> g_bindingRows{ 0 };
		std::atomic<uint32_t> g_forwardShadingFlags{ 0 };
		std::atomic<bool> g_fourClosures{ false };
		// The programs published for the path tracer (stage 9).
		std::mutex g_pathTraceProgramsMutex;
		std::shared_ptr<const BrMaterialPathTracePrograms> g_pathTracePrograms = std::make_shared<BrMaterialPathTracePrograms>();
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

		// A program bin's defines: the module's, and no embedded debug info (PSOManager.cpp, BR_SHADER_OMIT_DEBUG_INFO). Program
		// bins are many and generated; debug info is about a third of each compile (Materials_Cutover.md stage 5b, P3).
		// BR_PROGRAM_SHADER_DEBUG_INFO=1 keeps it; the define is in the store key, so either choice keeps its own artifacts.
		std::vector<org::modules::PipelineShaderDefine> HostProgramBinDefines(std::string_view includePath, std::string_view ns) {
			auto defines = ::materials::evaluation::ProgramBinDefines(includePath, ns);
			static const bool keepDebugInfo = [] {
				const char* value = std::getenv("BR_PROGRAM_SHADER_DEBUG_INFO");
				return value && value[0] == '1';
			}();
			if (!keepDebugInfo) defines.push_back({ L"BR_SHADER_OMIT_DEBUG_INFO", L"1" });
			return defines;
		}

		// A forward bucket's defines (stage 6): the bin's, with the forward host in place of the evaluation entry.
		std::vector<org::modules::PipelineShaderDefine> ForwardDefinesFromBin(std::vector<org::modules::PipelineShaderDefine> defines) {
			std::erase_if(defines, [](const org::modules::PipelineShaderDefine& d) { return d.name == L"MATERIALS_EVALUATE_PROGRAM"; });
			defines.push_back({ L"BR_MATERIALS_FORWARD_PROGRAM", L"1" });
			return defines;
		}

		// The generated program root: files go to <shader source root>/generated/MaterialsPrograms, which the renderer registers as
		// the MaterialsPrograms/ include prefix (BrModuleShaderRoots.cpp).
		::materials::MaterialProgramSources& Sources() {
			static ::materials::MaterialProgramSources sources(br::shaderstore::SourceRoot() / L"generated");
			return sources;
		}

		// The archive beside the compile manifest: <cache root>/shaders/MaterialsPrograms (RestoreArchivedMaterialProgramSources).
		::materials::MaterialProgramSources& ArchivedSources() {
			static ::materials::MaterialProgramSources sources(GetCacheRootPath() / L"shaders");
			return sources;
		}

		bool ReadFileBytes(const std::filesystem::path& file, std::string& bytes) {
			std::ifstream in(file, std::ios::binary);
			if (!in) return false;
			bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
			return true;
		}

		// Writes a file through a temporary and a rename, so a compile never reads a partial file. A file already holding the
		// bytes is left alone (generated files are named by their content).
		bool WriteFileAtomically(const std::filesystem::path& target, const std::string& bytes, std::string& error) {
			if (std::string existing; ReadFileBytes(target, existing) && existing == bytes) return true;
			std::error_code ec;
			std::filesystem::create_directories(target.parent_path(), ec);
			const std::filesystem::path temp = target.wstring() + L".tmp";
			{
				std::ofstream out(temp, std::ios::binary | std::ios::trunc);
				out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
				if (!out) {
					error = "cannot write " + temp.string();
					return false;
				}
			}
			std::filesystem::rename(temp, target, ec);
			if (ec) {
				std::filesystem::remove(temp, ec);
				error = "cannot rename onto " + target.string();
				return false;
			}
			return true;
		}

		// The displacement dispatch (stage 4c2; BrMaterialPrograms.h): every case this process has bound, by case, and the dispatch
		// files made from them.
		struct DisplacementCase {
			std::string includePath; // the program's file, MaterialsPrograms/p_<key>.hlsli
			std::string ns;          // its namespace
		};
		struct DisplacementRegistry {
			std::mutex mutex;
			bool seeded = false;
			std::map<uint32_t, DisplacementCase> cases;
			std::shared_ptr<const BrMaterialDisplacementDispatch> target;
			std::unordered_map<uint64_t, std::shared_ptr<const BrMaterialDisplacementDispatch>> made;
			std::function<uint64_t()> active;
		};
		DisplacementRegistry& Displacements() {
			static DisplacementRegistry registry;
			return registry;
		}
		// The set the last preprocess wrote, beside the archived program files.
		constexpr const char* kDisplacementSetFile = "displacement_set.txt";

		// The dispatch file over `cases`, written to this process's generated folder and the archive; null with `error` set when it
		// cannot be written. Caller holds the registry's mutex.
		std::shared_ptr<const BrMaterialDisplacementDispatch> MakeDisplacementDispatchLocked(const std::map<uint32_t, DisplacementCase>& cases,
			std::string& error) {
			std::string includes, switchCases;
			for (const auto& [caseId, entry] : cases) {
				includes += std::format("#include \"{}\"\n", entry.includePath);
				switchCases += std::format("    case 0x{:08x}u:\n        displacement = {}::EvaluateDisplacement(s, row);\n        return true;\n",
					caseId, entry.ns);
			}
			const std::string body = includes + "\n// The program value of the case's program at s (MaterialsHostSample, a point); false: no such case.\n"
				"bool MaterialsDisplacementDispatch(uint caseId, MaterialsHostSample s, MaterialsInstanceRow row, out float4 displacement)\n"
				"{\n    displacement = 0.0f.xxxx;\n    switch (caseId)\n    {\n" + switchCases + "    default:\n        return false;\n    }\n}\n";
			uint64_t id = 0xcbf29ce484222325ull;
			for (const unsigned char c : body) {
				id ^= c;
				id *= 0x100000001b3ull;
			}
			if (id == 0u) id = 1u;
			auto dispatch = std::make_shared<BrMaterialDisplacementDispatch>();
			dispatch->id = id;
			const std::string fileName = std::format("d_{:016x}.hlsli", id);
			dispatch->includePath = "MaterialsPrograms/" + fileName;
			for (const auto& [caseId, entry] : cases) dispatch->cases.push_back(caseId);
			dispatch->defineValue = L"\"" + std::wstring(dispatch->includePath.begin(), dispatch->includePath.end()) + L"\"";
			const std::string text = std::format("// Generated by BasicRenderer's program table (BrMaterialPrograms.cpp): the displacement dispatch over {} "
				"programs.\n// Named by its content; never rewritten (docs/material/Materials_Cutover.md stage 4c2).\n#ifndef MATERIALS_DISPLACEMENT_DISPATCH_{:016x}\n"
				"#define MATERIALS_DISPLACEMENT_DISPATCH_{:016x}\n\n{}\n#endif\n", cases.size(), id, id, body);
			if (!WriteFileAtomically(Sources().Directory() / fileName, text, error) ||
				!WriteFileAtomically(ArchivedSources().Directory() / fileName, text, error)) {
				return nullptr;
			}
			return dispatch;
		}

		// Makes the target the dispatch over every case (once per set). Caller holds the registry's mutex.
		void RetargetDisplacementLocked(DisplacementRegistry& registry) {
			std::string error;
			auto dispatch = MakeDisplacementDispatchLocked(registry.cases, error);
			if (!dispatch) {
				spdlog::error("Material programs: cannot write the displacement dispatch over {} programs ({}); the passes keep {:016x}",
					registry.cases.size(), error, registry.target ? registry.target->id : 0u);
				return;
			}
			registry.made[dispatch->id] = dispatch;
			if (!registry.target || registry.target->id != dispatch->id) {
				spdlog::info("Material programs: displacement dispatch {:016x} over {} programs", dispatch->id, dispatch->cases.size());
			}
			registry.target = std::move(dispatch);
		}

		// The first use: the preprocess's set (its program files restored from the archive when this process's folder lacks
		// them), else none. Caller holds the registry's mutex.
		void SeedDisplacementsLocked(DisplacementRegistry& registry) {
			if (registry.seeded) return;
			registry.seeded = true;
			std::ifstream in(ArchivedSources().Directory() / kDisplacementSetFile, std::ios::binary);
			size_t missing = 0;
			for (std::string line; std::getline(in, line);) {
				std::istringstream fields(line);
				std::string caseText, includePath, ns;
				if (!(fields >> caseText >> includePath >> ns)) continue;
				const uint32_t caseId = static_cast<uint32_t>(std::strtoul(caseText.c_str(), nullptr, 16));
				const std::string fileName = includePath.substr(includePath.find_last_of('/') + 1u);
				const std::filesystem::path local = Sources().Directory() / fileName;
				std::error_code ec;
				if (!std::filesystem::exists(local, ec)) {
					std::string bytes, error;
					if (!ReadFileBytes(ArchivedSources().Directory() / fileName, bytes) || !WriteFileAtomically(local, bytes, error)) {
						++missing;
						continue;
					}
				}
				if (caseId != 0u) registry.cases.emplace(caseId, DisplacementCase{ includePath, ns });
			}
			if (missing != 0u) spdlog::warn("Material programs: {} programs of the preprocess's displacement set have no file; left out", missing);
			RetargetDisplacementLocked(registry);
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
		// Footprint words per instance row (materialFootprint.hlsli MATERIALS_FOOTPRINT_BASES).
		constexpr uint32_t kFootprintBases = slab::mg::kFeedbackMaxBases;

		template <class T>
		std::shared_ptr<DynamicStructuredBuffer<T>> MakeTable(uint32_t capacity, const char* name, bool uav = false) {
			auto buffer = DynamicStructuredBuffer<T>::CreateShared(capacity, name, uav);
			org::memory::SetResourceUsageHint(*buffer, "Material programs");
			return buffer;
		}
	} // namespace

	struct BrMaterialProgramTable::Program {
		uint64_t key = 0;     // the bin's compile-flag key
		uint32_t recordWords = 0;
		uint32_t closures = 0; // after the high preset's fit
		uint32_t bin = UINT32_MAX;
		bool requested = false;
		org::modules::ModulePipeline pipeline;
		std::string name;
		std::string fileKey;       // m_programByKey's key
		uint32_t instances = 0;    // instance rows of this program in use
		uint32_t idleCommits = 0;  // commits in a row with no instance
		bool retired = false;      // bin released, pipeline dropped; the index is never reused
		bool live = false;         // a binding into its bin went live
		slab::mg::ConstantLayout dynamicLayout;  // the per-frame dynamic slots (material.*), for SetDynamicValue's records
		slab::mg::ConstantLayout instanceLayout; // the per-instance slots (instance.*), for SetInstanceValue's records
		slab::mg::FeedbackPlan feedback;		 // footprint feedback: per role, its base and offset (MaterialFeedback.h)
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
		uint32_t displacementCase = 0; // its displacement case (stage 4c2), 0: it has no displacement output
		// Its compiled program and generated source (the instance is the first binding's): coalesced instances are packed with it.
		MaterialProgramBinding binding;
		uint32_t pixels = 0;                 // its bin's pixels at the last pixel count readback (stage 5d)
		uint32_t smallReadbacks = 0;         // readbacks in a row under the coalescing threshold, with pixels
		uint32_t coalescedInto = UINT32_MAX; // the family parent its live rows run on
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
		// Ray-traced reflections (stage 7): the ray hit variant, requested at the first commit; live once built.
		org::modules::ModulePipeline rayHit;
		bool rayHitLive = false;
		bool InFamily() const { return binding.program && binding.program->family.valid; }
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

	uint32_t BrMaterialDisplacementCase(const slab::mg::GeneratedProgram& source) {
		if (!source.ok || source.displacementUvSet == slab::mg::kInvalid || source.displacementRoles.empty()) return 0u;
		const uint32_t caseId = static_cast<uint32_t>(source.key);
		return caseId != 0u ? caseId : 1u;
	}

	std::shared_ptr<const BrMaterialDisplacementDispatch> BrMaterialDisplacementDispatchTarget() {
		auto& registry = Displacements();
		std::scoped_lock lock(registry.mutex);
		SeedDisplacementsLocked(registry);
		return registry.target;
	}

	void SetBrMaterialDisplacementDispatchActive(std::function<uint64_t()> active) {
		auto& registry = Displacements();
		std::scoped_lock lock(registry.mutex);
		registry.active = std::move(active);
	}

	std::shared_ptr<const BrMaterialDisplacementDispatch> WriteContentDisplacementDispatch(std::span<const slab::mg::GeneratedProgram> sources,
		std::string& error) {
		std::map<uint32_t, DisplacementCase> cases;
		std::string set;
		for (const auto& source : sources) {
			const uint32_t caseId = BrMaterialDisplacementCase(source);
			if (caseId == 0u) continue;
			if (const auto [it, inserted] = cases.emplace(caseId, DisplacementCase{ source.includePath, source.ns }); !inserted) {
				if (it->second.includePath != source.includePath) {
					spdlog::warn("Material programs: displacement case {:08x} of {} is also {}'s; left out", caseId, source.fileName,
						it->second.includePath);
				}
				continue;
			}
			set += std::format("{:08x} {} {}\n", caseId, source.includePath, source.ns);
		}
		auto& registry = Displacements();
		std::scoped_lock lock(registry.mutex);
		auto dispatch = MakeDisplacementDispatchLocked(cases, error);
		if (!dispatch) return nullptr;
		if (!WriteFileAtomically(ArchivedSources().Directory() / kDisplacementSetFile, set, error)) return nullptr;
		return dispatch;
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

	size_t RestoreArchivedMaterialProgramSources() {
		const std::filesystem::path from = ArchivedSources().Directory();
		const std::filesystem::path to = Sources().Directory();
		std::error_code ec;
		if (!std::filesystem::is_directory(from, ec) || std::filesystem::equivalent(from, to, ec)) return 0;
		std::filesystem::create_directories(to, ec);
		size_t copied = 0, differing = 0;
		for (std::filesystem::directory_iterator it(from, ec), end; !ec && it != end; it.increment(ec)) {
			const std::filesystem::path& file = it->path();
			const std::wstring name = file.filename().wstring();
			// Program files and displacement dispatches (stage 4c2).
			if (!it->is_regular_file() || !(name.starts_with(L"p_") || name.starts_with(L"d_")) || file.extension() != L".hlsli") continue;
			std::string bytes;
			if (!ReadFileBytes(file, bytes)) continue;
			// A file is named by its content key, so one already present must hold the same bytes (MaterialProgramSources).
			const std::filesystem::path target = to / file.filename();
			if (std::string existing; ReadFileBytes(target, existing)) {
				differing += existing != bytes ? 1u : 0u;
				continue;
			}
			// Written to a temporary and renamed, as MaterialProgramSources does: a compile never reads a partial file.
			const std::filesystem::path temp = target.wstring() + L".restore.tmp";
			{
				std::ofstream out(temp, std::ios::binary | std::ios::trunc);
				out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
				if (!out) continue;
			}
			std::error_code renameError;
			std::filesystem::rename(temp, target, renameError);
			if (renameError) {
				std::filesystem::remove(temp, renameError);
				continue;
			}
			++copied;
		}
		if (copied != 0u || differing != 0u) {
			spdlog::info("Material programs: restored {} generated program files from {} to {}{}", copied, from.string(), to.string(),
				differing != 0u ? std::format(" ({} present with other bytes, left alone)", differing) : std::string{});
		}
		return copied;
	}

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
			return r;
		}();
		return registry;
	}

	const slab::mg::CompileOptions& ContentProgramOptions() {
		static const slab::mg::CompileOptions options = [] {
			slab::mg::CompileOptions o;
			o.families.push_back(slab::mg::library::OpenPBRSurfaceFamily());
			return o;
		}();
		return options;
	}

	std::vector<org::modules::PipelineShaderDefine> WriteContentProgramSource(const slab::mg::GeneratedProgram& source, std::string& error) {
		const ::materials::MaterialProgramSources::Result written = Sources().Ensure(source);
		if (!written.ok) {
			error = "cannot write the program's file: " + written.error;
			return {};
		}
		if (const auto archived = ArchivedSources().Ensure(source); !archived.ok) {
			error = "cannot archive the program's file: " + archived.error;
			return {};
		}
		return HostProgramBinDefines(written.includePath, source.ns);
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
		// The contributor's pass is not a bin: no evaluation entry.
		std::erase_if(result.defines, [](const org::modules::PipelineShaderDefine& d) { return d.name == L"MATERIALS_EVALUATE_PROGRAM"; });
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
		// The proxy's arguments for one material: br_openpbr_surface with no texture, opaque, two-sided (a back face then shades
		// as the fixed path's two-sided resolve does; a one-sided material never shows one), the vertex colour stream on. Every
		// number is instance data, so every material reaches the same program. A texture's mean is not known on the CPU: a
		// textured base colour takes 0.2 of its factor (a dark default: at 0.5 SaveLab's proxies were far brighter than its
		// textures, stage 5c), another textured factor half its value, an emission texture none (glow maps are mostly black).
		slab::mg::library::OpenPBRSurfaceArguments ProxyArguments(const slab::mg::library::OpenPBRSurfaceArguments& from) {
			slab::mg::library::OpenPBRSurfaceArguments a;
			a.name = "br.proxy";
			const double baseScale = from.baseColorTexture.Present() ? 0.2 : 1.0;
			for (int c = 0; c < 3; ++c) a.baseColor[c] = from.baseColor[c] * baseScale;
			a.vertexColor = true;
			a.metalness = from.metalness * (from.metalnessTexture.Present() ? 0.5 : 1.0);
			a.roughness = from.roughness * (from.roughnessTexture.Present() ? 0.5 : 1.0);
			a.diffuseRoughness = from.diffuseRoughness;
			a.dielectricF0 = from.dielectricF0;
			a.metalF0Scale = from.metalF0Scale;
			a.emission = from.emissionTexture.Present() ? std::array<double, 3>{ 0.0, 0.0, 0.0 } : from.emission;
			a.alphaMode = slab::mg::AlphaMode::Opaque;
			a.twoSided = true;
			return a;
		}

		// Distinct values the proxy program is compiled with: each finds its slot in the instance (ProxySlots).
		slab::mg::library::OpenPBRSurfaceArguments SentinelProxyArguments() {
			slab::mg::library::OpenPBRSurfaceArguments a = ProxyArguments({});
			a.baseColor = { 0.1031, 0.1032, 0.1033 };
			a.metalness = 0.1034;
			a.roughness = 0.1035;
			a.diffuseRoughness = 0.1036;
			a.dielectricF0 = { 0.1037, 0.1038, 0.1039 };
			a.metalF0Scale = 0.1041;
			a.emission = { 0.1042, 0.1043, 0.1044 };
			return a;
		}

		struct ProxyProgramState {
			bool ok = false;
			std::string error;
			MaterialProgramBinding binding; // the program, the sentinel instance, the generated source
			// Per material-constant slot: which argument it holds (ProxyField), or -1.
			std::vector<int> fields;
		};
		enum ProxyField : int { BaseColor, Metalness, Roughness, DiffuseRoughness, DielectricF0, MetalF0Scale, Emission, ProxyFieldCount };

		const ProxyProgramState& ProxyProgram() {
			static const ProxyProgramState state = [] {
				ProxyProgramState s;
				const auto sentinel = SentinelProxyArguments();
				const auto compiled = slab::mg::CompileMaterial(slab::mg::library::BuildOpenPBRSurface(sentinel), ContentProgramProviders(),
					ContentProgramOptions());
				if (!compiled.Ok() || slab::mg::HasErrors(compiled.diagnostics)) {
					s.error = slab::mg::FormatDiagnostics(compiled.diagnostics);
					return s;
				}
				s.binding.material = "br.proxy";
				s.binding.program = compiled.program;
				s.binding.instance = compiled.instance;
				s.binding.source = slab::mg::GenerateProgramHlsl(*compiled.program, ContentProgramProviders());
				if (!s.binding.source.ok) {
					s.error = "the proxy program does not generate";
					return s;
				}
				// Each slot holding a sentinel holds that argument (a colour: its three components).
				const auto close = [](double a, double b) { return std::abs(a - b) < 1e-9; };
				const std::array<std::array<double, 3>, ProxyFieldCount> marks{ { { 0.1031, 0.1032, 0.1033 }, { 0.1034, -1, -1 },
					{ 0.1035, -1, -1 }, { 0.1036, -1, -1 }, { 0.1037, 0.1038, 0.1039 }, { 0.1041, -1, -1 }, { 0.1042, 0.1043, 0.1044 } } };
				std::array<bool, ProxyFieldCount> found{};
				s.fields.assign(compiled.instance.values.size(), -1);
				for (size_t slot = 0; slot < compiled.instance.values.size(); ++slot) {
					const slab::mg::Value& v = compiled.instance.values[slot];
					for (int field = 0; field < ProxyFieldCount; ++field) {
						const auto& m = marks[field];
						const uint32_t components = m[1] < 0.0 ? 1u : 3u;
						if (v.Components() < components) continue;
						bool match = true;
						for (uint32_t c = 0; c < components; ++c) match = match && close(v.f[c], m[c]);
						if (!match) continue;
						s.fields[slot] = field;
						found[field] = true;
						break;
					}
				}
				for (int field = 0; field < ProxyFieldCount; ++field) {
					if (!found[field]) spdlog::warn("Material programs: the proxy program has no slot for argument {}; it keeps the default", field);
				}
				s.ok = true;
				return s;
			}();
			return state;
		}
	} // namespace

	const MaterialProgramBinding* BrMaterialProxyProgram() {
		const ProxyProgramState& proxy = ProxyProgram();
		if (!proxy.ok) {
			static std::once_flag reported;
			std::call_once(reported, [&] { spdlog::error("Material programs: the proxy program does not compile: {}", proxy.error); });
			return nullptr;
		}
		return &proxy.binding;
	}

	std::optional<slab::mg::Instance> MakeBrMaterialProxyInstance(const slab::mg::library::OpenPBRSurfaceArguments& arguments) {
		const ProxyProgramState& proxy = ProxyProgram();
		if (!proxy.ok) return std::nullopt;
		const auto a = ProxyArguments(arguments);
		slab::mg::Instance instance = proxy.binding.instance;
		instance.familyBlock.clear();
		instance.familyBindings.clear();
		for (size_t slot = 0; slot < proxy.fields.size(); ++slot) {
			slab::mg::Value& v = instance.values[slot];
			switch (proxy.fields[slot]) {
			case BaseColor: for (int c = 0; c < 3; ++c) v.f[c] = a.baseColor[c]; break;
			case Metalness: v.f[0] = a.metalness; break;
			case Roughness: v.f[0] = a.roughness; break;
			case DiffuseRoughness: v.f[0] = a.diffuseRoughness; break;
			case DielectricF0: for (int c = 0; c < 3; ++c) v.f[c] = a.dielectricF0[c]; break;
			case MetalF0Scale: v.f[0] = a.metalF0Scale; break;
			case Emission: for (int c = 0; c < 3; ++c) v.f[c] = a.emission[c]; break;
			default: break;
			}
		}
		instance.block = slab::mg::EncodeConstantBlock(proxy.binding.program->Constants(), instance.values);
		return instance;
	}

	uint32_t BrMaterialProgramBindingRows() { return g_bindingRows.load(std::memory_order_acquire); }
	void NoteBrMaterialVoxelGeometryRows(std::span<const uint32_t> materialRows) {
		auto& voxels = VoxelRows();
		std::scoped_lock lock(voxels.mutex);
		for (const uint32_t row : materialRows) {
			if (voxels.rows.insert(row).second) voxels.fresh.push_back(row);
		}
	}
	bool BrMaterialProgramsHaveFourClosures() { return g_fourClosures.load(std::memory_order_acquire); }

	std::shared_ptr<const BrMaterialPathTracePrograms> BrMaterialPathTraceProgramSet() {
		std::scoped_lock lock(g_pathTraceProgramsMutex);
		return g_pathTracePrograms;
	}

	BrMaterialProgramTable::BrMaterialProgramTable()
		: m_demand(std::make_shared<std::atomic<uint64_t>>(0u)), m_readbackInFlight(std::make_shared<std::atomic<bool>>(false)) {
		m_bindings = MakeTable<BindingEntry>(1024u, "Materials::Programs::Bindings");
		m_rows = MakeTable<::materials::MaterialInstanceRow>(64u, "Materials::Programs::Rows");
		m_constants = MakeTable<Row16>(1024u, "Materials::Programs::Constants");
		m_spans = MakeTable<::materials::MaterialBindingSpanEntry>(256u, "Materials::Programs::Spans");
		m_dynamicOffsets = MakeTable<uint32_t>(64u, program_res::DynamicOffsets);
		m_dynamic = MakeTable<Row16>(16u, program_res::Dynamic);
		m_instanceRecords = MakeTable<Row16>(16u, program_res::InstanceRecords);
		m_binRecordWordsBuffer = MakeTable<uint32_t>(256u, "Materials::Evaluation::BinRecordWords");
		m_recordBases = MakeTable<uint32_t>(256u, "Materials::Evaluation::RecordBases", true);
		m_recordPool = MakeTable<uint32_t>(::materials::surface::kRecordPoolInitialWords, "Materials Surface Record Pool", true);
		m_recordCursor = MakeTable<uint32_t>(::materials::surface::kRecordCursorWords, "Materials Surface Record Cursor", true);
		// Every table starts zeroed: no binding, no bin with records.
		m_bindings->ReplaceData(std::vector<BindingEntry>(1024u));
		m_binRecordWords.assign(256u, 0u);
		m_binRecordWordsBuffer->ReplaceData(m_binRecordWords);
		m_rows->ReplaceData(std::vector<::materials::MaterialInstanceRow>(1u));
		// The cursor too. The demand readback runs after whichever graph runs next, which in the first frames can be one
		// without the classification (ClearMaterialCountersCS), so an unwritten cursor was read back as demand: once, 0xE0000000
		// words, a 16 GB pool and a failed submission (Materials_Cutover.md stage 2c).
		m_recordCursor->ReplaceData(std::vector<uint32_t>(::materials::surface::kRecordCursorWords, 0u));
		m_constants->ReplaceData(std::vector<Row16>(1u));
		m_spans->ReplaceData(std::vector<::materials::MaterialBindingSpanEntry>(1u));
		m_dynamicOffsets->ReplaceData(std::vector<uint32_t>(64u, UINT32_MAX));
		m_dynamic->ReplaceData(std::vector<Row16>(1u));
		m_instanceRecords->ReplaceData(std::vector<Row16>(1u)); // the header alone: capacity 0
		// No footprint reported (materialFootprint.hlsli's empty word).
		m_footprintWords = 64u * kFootprintBases;
		m_footprints = MakeTable<uint32_t>(m_footprintWords, program_res::Footprints, true);
		m_footprints->ReplaceData(std::vector<uint32_t>(m_footprintWords, slab::mg::kFootprintNone));
		m_footprintReadback = std::make_shared<WordsReadback>();
		m_pixelReadback = std::make_shared<WordsReadback>();
		m_oldPathCounters = MakeTable<uint32_t>(kOldPathCounterWords, program_res::OldPathCounters, true);
		m_oldPathCounters->ReplaceData(std::vector<uint32_t>(kOldPathCounterWords, 0u));
		m_oldPathReadback = std::make_shared<WordsReadback>();
		// No row displaces through a program yet.
		m_displacement = MakeTable<DisplacementEntry>(1024u, program_res::Displacement);
		m_displacement->ReplaceData(std::vector<DisplacementEntry>(1024u));
		// No row draws in a forward bucket yet; no bucket is known.
		m_forwardBuckets = MakeTable<ForwardBucketEntry>(1024u, program_res::ForwardBuckets);
		m_forwardBuckets->ReplaceData(std::vector<ForwardBucketEntry>(1024u));
		m_bucketFlags = MakeTable<uint32_t>(64u, program_res::BucketFlags);
		m_bucketFlags->ReplaceData(std::vector<uint32_t>(64u, 0u));
		// No row's ray hits evaluate through a program yet.
		m_rayHitBins = MakeTable<uint32_t>(1024u, program_res::RayHitBins);
		m_rayHitBins->ReplaceData(std::vector<uint32_t>(1024u, UINT32_MAX));
		// No row has a proxy instance yet.
		m_proxyRows = MakeTable<uint32_t>(1024u, program_res::ProxyRows);
		m_proxyRows->ReplaceData(std::vector<uint32_t>(1024u, 0u));
	}

	BrMaterialProgramTable::~BrMaterialProgramTable() = default;

	void BrMaterialProgramTable::AddResources(ResourceMap& resources) const {
		resources[program_res::Bindings] = m_bindings;
		resources[program_res::Rows] = m_rows;
		resources[program_res::Constants] = m_constants;
		resources[program_res::Spans] = m_spans;
		resources[program_res::DynamicOffsets] = m_dynamicOffsets;
		resources[program_res::Dynamic] = m_dynamic;
		resources[program_res::InstanceRecords] = m_instanceRecords;
		resources[program_res::Footprints] = m_footprints;
		resources[program_res::Displacement] = m_displacement;
		resources[program_res::ForwardBuckets] = m_forwardBuckets;
		resources[program_res::BucketFlags] = m_bucketFlags;
		resources[program_res::RayHitBins] = m_rayHitBins;
		resources[program_res::ProxyRows] = m_proxyRows;
		resources[program_res::OldPathCounters] = m_oldPathCounters;
		resources[::materials::evaluation::res::BinRecordWords] = m_binRecordWordsBuffer;
		resources[::materials::evaluation::res::RecordBases] = m_recordBases;
		resources[::materials::surface::RecordPool] = m_recordPool;
		resources[::materials::surface::RecordCursor] = m_recordCursor;
	}

	void BrMaterialProgramTable::EnsureBinCapacity(uint32_t bins) {
		if (bins <= m_binRecordWords.size()) return;
		m_binRecordWords.resize(bins, 0u);
		m_recordBases->Resize(bins);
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
		m_dirty = true;
		spdlog::info("Material programs: '{}' bound to {} material row(s), program {} ({} record words, {} closures after the fit)",
			binding.material, materialRows.size(), programIndex, m_programs[programIndex]->recordWords,
			binding.program->fits.front().plan.after.closures);
		return {};
	}

	uint32_t BrMaterialProgramTable::EnsureProgram(const MaterialProgramBinding& binding, std::string& error) {
		// One table entry per generated program.
		const std::string fileKey = binding.source.fileName;
		if (const auto found = m_programByKey.find(fileKey); found != m_programByKey.end()) return found->second;
		const ::materials::MaterialProgramSources::Result written = Sources().Ensure(binding.source);
		if (!written.ok) {
			error = "cannot write the program's file: " + written.error;
			return UINT32_MAX;
		}
		// The archive only lets a later preprocess warm the program; the binding does not depend on it.
		if (const auto archived = ArchivedSources().Ensure(binding.source); !archived.ok) {
			static std::once_flag reported;
			std::call_once(reported, [&] {
				spdlog::warn("Material programs: cannot archive '{}' beside the compile manifest ({}); a preprocess will not warm it",
					binding.source.fileName, archived.error);
			});
		}
		const uint32_t programIndex = static_cast<uint32_t>(m_programs.size());
		auto program = std::make_unique<Program>();
		program->key = kMaterialProgramBinFlag | programIndex;
		// The high preset's record (OD5: at most 96 bytes), in words. A program whose every pixel is simple (one Slab, no glint,
		// F90 derived: SurfaceShape::maySimple) never writes one, so its bin reserves none; its pixels take the simple projection,
		// which for such a tree is the tree itself.
		program->recordWords = binding.program->surface.maySimple ? 0u : (binding.program->fits.front().recordBytes + 3u) / 4u;
		program->closures = binding.program->fits.front().plan.after.closures;
		program->name = binding.material + " (" + fileKey + ")";
		program->fileKey = fileKey;
		program->dynamicLayout = binding.program->Constants(slab::mg::ConstantClass::PerFrameDynamic);
		program->instanceLayout = binding.program->Constants(slab::mg::ConstantClass::PerInstance);
		program->feedback = binding.source.feedback;
		program->binding = binding;
		{
			// Roles that report through no base of their own take their instance's finest (ReportFootprints): say which, once.
			uint32_t without = 0;
			std::string reason;
			for (const auto& role : program->feedback.roles) {
				if (role.base != slab::mg::kInvalid && role.offsetKnown) continue;
				if (role.reason == "not sampled") continue;
				if (reason.empty()) reason = role.reason;
				++without;
			}
			if (without != 0u) {
				spdlog::info("Material programs: {}: {} of {} texture roles report without a base or offset of their own ({}); they take "
					"the instance's finest footprint", program->name, without, program->feedback.roles.size(), reason);
			}
		}
		{
			auto& registry = Registry();
			std::scoped_lock lock(registry.mutex);
			if (registry.defines.size() <= programIndex) registry.defines.resize(programIndex + 1u);
			registry.defines[programIndex] = HostProgramBinDefines(written.includePath, binding.source.ns);
			// The proxy's bins also serve rows bound to programs whose geometry variant is not live yet: they read the row's
			// proxy instance (materials_program_pixel.hlsli; Materials_Cutover.md stage 14b).
			if (&binding == BrMaterialProxyProgram()) registry.defines[programIndex].push_back({ L"MATERIALS_PROGRAM_PROXY", L"1" });
		}
		// A displacement case joins the dispatch the displacing passes build (stage 4c2).
		program->displacementCase = BrMaterialDisplacementCase(binding.source);
		if (program->displacementCase != 0u) {
			auto& displacements = Displacements();
			std::scoped_lock lock(displacements.mutex);
			SeedDisplacementsLocked(displacements);
			const auto [it, inserted] = displacements.cases.emplace(program->displacementCase, DisplacementCase{ written.includePath, binding.source.ns });
			if (inserted) {
				RetargetDisplacementLocked(displacements);
			} else if (it->second.includePath != written.includePath) {
				spdlog::warn("Material programs: displacement case {:08x} of {} is also {}'s; {} displaces by its material row",
					program->displacementCase, fileKey, it->second.includePath, program->name);
				program->displacementCase = 0u;
			}
		}
		// Forward/AVBOIT (stages 6 and 6c): a blended program without displacement runs its kernel in AVBOIT's pixel shaders, in
		// buckets keyed by its slot and the skinned bit. The defines are the bin's, with the forward host in place of the
		// evaluation entry.
		program->forward.eligible = binding.program->alphaMode == slab::mg::AlphaMode::Blend && program->displacementCase == 0u &&
			programIndex + 1u <= kMaterialRasterMaxForwardProgramSlot;
		if (program->forward.eligible) {
			for (uint32_t skinned = 0; skinned < 2u; ++skinned) {
				program->forward.buckets[skinned].flags = BrMaterialProgramForwardFlags(binding.program->twoSided, skinned != 0u,
					programIndex + 1u);
			}
			auto defines = ForwardDefinesFromBin(HostProgramBinDefines(written.includePath, binding.source.ns));
			auto& registry = Registry();
			std::scoped_lock lock(registry.mutex);
			if (registry.forwardDefines.size() <= programIndex) registry.forwardDefines.resize(programIndex + 1u);
			registry.forwardDefines[programIndex] = std::move(defines);
		}
		m_programs.push_back(std::move(program));
		m_programByKey.emplace(fileKey, programIndex);
		return programIndex;
	}

	std::string BrMaterialProgramTable::BindRow(const MaterialProgramBinding& binding, uint32_t materialRow, const ::materials::ResolveProgramTexture& resolve,
		const slab::mg::Instance* proxy) {
		if (!binding.program || !binding.source.ok) return "the program did not compile or generate";
		if (!binding.program->fitted || binding.program->fits.empty()) return "the program has no fit plans (the kernel needs them)";
		std::string error;
		const uint32_t programIndex = EnsureProgram(binding, error);
		if (programIndex == UINT32_MAX) return error;
		// Every stream the program reads counts as present: the host returns each stream's default where a mesh lacks it.
		const std::vector<std::string>& streams = binding.source.streams;
		try {
			if (const auto found = m_rowInstances.find(materialRow); found != m_rowInstances.end() && found->second.program == programIndex) {
				m_instances.Replace(found->second.instanceRow, *binding.program, binding.instance, binding.source, streams, resolve, false);
				SetInstanceFeedback(found->second.instanceRow, programIndex, *binding.program, binding.instance);
				// A row live on a family parent repacks its instance there too (stage 5d).
				if (const auto family = m_rowFamilies.find(materialRow); family != m_rowFamilies.end() && !binding.instance.familyBlock.empty()) {
					family->second.block = binding.instance.familyBlock;
					family->second.bindings = binding.instance.familyBindings;
					for (uint32_t r = 0; r < family->second.bindings.size(); ++r) family->second.textures[r] = resolve(r, family->second.bindings[r]);
					if (const auto live = m_liveRows.find(materialRow); live != m_liveRows.end()) {
						const uint32_t liveProgram = m_instances.Rows()[live->second].program;
						if (liveProgram != programIndex && liveProgram != m_proxyProgram) {
							if (const auto instance = MakeFamilyInstance(liveProgram, family->second)) {
								const MaterialProgramBinding& parent = m_programs[liveProgram]->binding;
								m_instances.Replace(live->second, *parent.program, *instance, parent.source, parent.source.streams,
									FamilyResolve(liveProgram, family->second), false);
								SetInstanceFeedback(live->second, liveProgram, *parent.program, *instance);
							}
						}
					}
				}
				// Its proxy instance too (the path tracer's fallback, stage 9).
				if (proxy && m_proxyProgram != UINT32_MAX) {
					if (const auto proxyRow = m_rowProxies.find(materialRow); proxyRow != m_rowProxies.end()) {
						const MaterialProgramBinding& proxyBinding = *BrMaterialProxyProgram();
						m_instances.Replace(proxyRow->second, *proxyBinding.program, *proxy, proxyBinding.source, proxyBinding.source.streams,
							resolve, false);
						SetInstanceFeedback(proxyRow->second, m_proxyProgram, *proxyBinding.program, *proxy);
					}
				}
				m_dirty = true;
				return {};
			}
			const uint32_t instanceRow = AddInstance(programIndex, binding, streams, resolve);
			DropPendingRow(materialRow);
			// The row's target: its own use, and the pending binding's. The live binding (if any) keeps its instance until the new
			// one goes live.
			if (const auto old = m_rowInstances.find(materialRow); old != m_rowInstances.end()) ReleaseInstanceUse(old->second.instanceRow);
			m_rowInstances[materialRow] = { programIndex, instanceRow };
			AddInstanceUse(instanceRow);
			AddInstanceUse(instanceRow);
			m_pending.push_back({ programIndex, instanceRow, { materialRow } });
			ReportDisplacementTextures(instanceRow, programIndex);
			if (IsVoxelGeometryRow(materialRow)) WantVoxelVariant(programIndex);
			// Its family data, for running on a parent (stage 5d): the textures resolved now, by family role.
			if (binding.program->family.valid && !binding.instance.familyBlock.empty()) {
				RowFamily family{ binding.instance.familyBlock, binding.instance.familyBindings, {} };
				family.textures.reserve(family.bindings.size());
				for (uint32_t r = 0; r < family.bindings.size(); ++r) family.textures.push_back(resolve(r, family.bindings[r]));
				m_rowFamilies[materialRow] = std::move(family);
			} else {
				m_rowFamilies.erase(materialRow);
			}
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
				if (const auto live = m_liveRows.find(materialRow); live != m_liveRows.end() && live->second < m_instances.Rows().size()
					&& m_instances.Rows()[live->second].program == m_proxyProgram)
					MoveLiveRow(materialRow, proxyRow, m_proxyProgram);
			}
		} catch (const std::exception& e) {
			return e.what();
		}
		m_dirty = true;
		return {};
	}

	uint32_t BrMaterialProgramTable::AddInstance(uint32_t programIndex, const MaterialProgramBinding& binding,
		const std::vector<std::string>& streams, const ::materials::ResolveProgramTexture& resolve) {
		const uint32_t row = m_instances.Add(programIndex, *binding.program, binding.instance, binding.source, streams, resolve, false);
		if (row >= m_instanceUses.size()) m_instanceUses.resize(row + 1u, 0u);
		SetInstanceFeedback(row, programIndex, *binding.program, binding.instance);
		++m_programs[programIndex]->instances;
		m_programs[programIndex]->idleCommits = 0;
		return row;
	}

	uint32_t BrMaterialProgramTable::AddInstance(uint32_t programIndex, const slab::mg::Instance& instance, const ::materials::ResolveProgramTexture& resolve) {
		const MaterialProgramBinding& binding = m_programs[programIndex]->binding;
		const uint32_t row = m_instances.Add(programIndex, *binding.program, instance, binding.source, binding.source.streams, resolve, false);
		if (row >= m_instanceUses.size()) m_instanceUses.resize(row + 1u, 0u);
		SetInstanceFeedback(row, programIndex, *binding.program, instance);
		++m_programs[programIndex]->instances;
		m_programs[programIndex]->idleCommits = 0;
		return row;
	}

	void BrMaterialProgramTable::SetInstanceFeedback(uint32_t instanceRow, uint32_t programIndex, const slab::mg::Program& program,
		const slab::mg::Instance& instance) {
		if (instanceRow >= m_instanceFeedbackOffsets.size()) m_instanceFeedbackOffsets.resize(instanceRow + 1u);
		m_instanceFeedbackOffsets[instanceRow] = slab::mg::FeedbackOffsets(program, instance, m_programs[programIndex]->feedback);
	}

	void BrMaterialProgramTable::AddInstanceUse(uint32_t instanceRow) { ++m_instanceUses[instanceRow]; }

	void BrMaterialProgramTable::ReleaseInstanceUse(uint32_t instanceRow) {
		if (instanceRow >= m_instanceUses.size() || m_instanceUses[instanceRow] == 0u) {
			spdlog::error("Material programs: instance row {} released more often than used", instanceRow);
			return;
		}
		if (--m_instanceUses[instanceRow] != 0u) return;
		const uint32_t program = m_instances.Rows()[instanceRow].program;
		m_instances.Remove(instanceRow);
		if (program < m_programs.size() && m_programs[program]->instances != 0u) --m_programs[program]->instances;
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
		const bool liveOnProxy = m_proxyProgram != UINT32_MAX && live != m_liveRows.end() && live->second < m_instances.Rows().size()
			&& m_instances.Rows()[live->second].program == m_proxyProgram;
		if (liveOnProxy) {
			DropPendingRow(materialRow);
			ReleaseRowProxy(materialRow);
			m_rowFamilies.erase(materialRow);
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

	void BrMaterialProgramTable::UnbindRow(uint32_t materialRow) {
		DropPendingRow(materialRow);
		ReleaseRowProxy(materialRow);
		m_rowFamilies.erase(materialRow);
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
		for (const auto& program : m_programs) {
			stats.programs += program->retired ? 0u : 1u;
			stats.retiredPrograms += program->retired ? 1u : 0u;
			stats.binsHeld += program->bin != UINT32_MAX ? 1u : 0u;
			if (program->bin != UINT32_MAX) stats.binEnd = (std::max)(stats.binEnd, program->bin + 1u);
			for (const auto& variant : program->geometryVariants) {
				if (variant.bin == UINT32_MAX) continue;
				++stats.binsHeld;
				++stats.geometryVariantBins;
				stats.binEnd = (std::max)(stats.binEnd, variant.bin + 1u);
			}
		}
		stats.instanceRows = static_cast<uint32_t>(m_instances.Rows().size());
		stats.freeInstanceRows = static_cast<uint32_t>(m_instances.FreeRows());
		for (size_t row = 0; 2u * row < m_bindingWords.size(); ++row) {
			stats.liveRows += m_bindingWords[2u * row] != 0u ? 1u : 0u;
		}
		for (const PendingBinding& p : m_pending) stats.pendingRows += static_cast<uint32_t>(p.materialRows.size());
		for (const auto& [row, instanceRow] : m_liveRows) {
			const uint32_t program = m_instances.Rows()[instanceRow].program;
			if (program == m_proxyProgram) {
				++stats.proxyRows;
			} else if (const auto target = m_rowInstances.find(row); target != m_rowInstances.end() && target->second.program != program) {
				++stats.coalescedRows;
			}
		}
		for (const auto& program : m_programs) stats.coalescedPrograms += !program->retired && program->coalescedInto != UINT32_MAX ? 1u : 0u;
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
		stats.oldPath = m_oldPath;
		stats.oldPathPeak = m_oldPathPeak;
		return stats;
	}

	void BrMaterialProgramTable::Commit(const std::function<unsigned(MaterialCompileFlags)>& acquireSlot,
		const std::function<void(MaterialCompileFlags)>& releaseSlot, const std::function<bool(MaterialCompileFlags)>& published,
		const RasterBuckets& buckets) {
		// Programs with no instance for RetireIdleCommits() commits: their bin goes back to the registry and their pipeline is
		// dropped. A later binding of the same program makes a new entry (new index, new key), so no key is ever reused.
		// The proxy's entry is made at the first commit (stage 14b): its pipelines, variants and path tracer closest hit build with
		// the base tables, so no row waits on the fixed path for it, and the path tracer holds its output until it is in.
		EnsureProxyProgram();
		for (auto& program : m_programs) {
			if (program->retired) continue;
			if (program->instances != 0u || (m_proxyProgram != UINT32_MAX && program.get() == m_programs[m_proxyProgram].get())) {
				program->idleCommits = 0;
				continue;
			}
			if (++program->idleCommits < RetireIdleCommits()) continue;
			if (program->bin != UINT32_MAX) {
				releaseSlot(static_cast<MaterialCompileFlags>(program->key));
				if (program->bin < m_binRecordWords.size()) m_binRecordWords[program->bin] = 0u;
				m_dirty = true;
			}
			for (auto& variant : program->geometryVariants) {
				if (variant.bin != UINT32_MAX) {
					releaseSlot(static_cast<MaterialCompileFlags>(program->key | variant.flag));
					if (variant.bin < m_binRecordWords.size()) m_binRecordWords[variant.bin] = 0u;
					m_dirty = true;
				}
				variant = Program::GeometryVariant{ variant.flag };
			}
			spdlog::info("Material programs: {} retired after {} commits unused; bin {} released", program->name, program->idleCommits,
				program->bin);
			for (const auto& bucket : program->forward.buckets) {
				if (!bucket.acquired) continue;
				buckets.releaseBucket(bucket.flags);
				m_dirty = true;
			}
			program->forward = Program::Forward{};
			program->rayHit = {};
			program->rayHitLive = false;
			program->bin = UINT32_MAX;
			program->pipeline = {};
			program->retired = true;
			program->live = false;
			m_programByKey.erase(program->fileKey);
		}
		// New programs: their bins, their records' size, their pipelines.
		for (auto& program : m_programs) {
			if (program->retired) continue;
			const auto flags = static_cast<MaterialCompileFlags>(program->key);
			if (program->bin == UINT32_MAX) {
				program->bin = acquireSlot(flags);
				if (program->bin >= m_binRecordWords.size()) {
					m_binRecordWords.resize(program->bin + 1u, 0u);
					m_recordBases->Resize(program->bin + 1u);
				}
				m_binRecordWords[program->bin] = program->recordWords;
				m_dirty = true;
			}
			if (!program->requested || !program->pipeline) {
				program->pipeline = RequestBrMaterialEvaluationProgram(flags);
				program->requested = true;
			}
			// The ray hit variant (stage 7), made with the program, not on demand; it runs in the program's bin index.
			if (!program->rayHit)
				program->rayHit = RequestBrMaterialEvaluationProgram(static_cast<MaterialCompileFlags>(program->key | kMaterialProgramRayHitGeometry));
			if (!program->rayHitLive && program->rayHit.Ready()) {
				program->rayHitLive = true;
				m_dirty = true;
			}
		}
		// A displacing program's Reyes variant is made when it is bound (D1), not on demand: a displaced material is a Reyes one.
		for (auto& program : m_programs) {
			if (!program->retired && program->displacementCase != 0u) program->geometryVariants[0].wanted = true;
		}
		// The dispatch the displacing passes run now: a row's displacement goes live once it has the row's case.
		{
			auto& displacements = Displacements();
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
				const auto flags = static_cast<MaterialCompileFlags>(program->key | variant.flag);
				if (variant.bin == UINT32_MAX) {
					variant.bin = acquireSlot(flags);
					if (variant.bin >= m_binRecordWords.size()) {
						m_binRecordWords.resize(variant.bin + 1u, 0u);
						m_recordBases->Resize(variant.bin + 1u);
					}
					m_binRecordWords[variant.bin] = program->recordWords;
					m_dirty = true;
				}
				if (!variant.pipeline) variant.pipeline = RequestBrMaterialEvaluationProgram(flags);
				if (!variant.live && variant.pipeline.Ready() && published(flags)) {
					variant.live = true;
					m_dirty = true;
					spdlog::info("Material programs: {} {} geometry variant live in bin {}", program->name,
						variant.flag == kMaterialProgramReyesPatchGeometry ? "Reyes patch" : "voxel", variant.bin);
				}
			}
		}
		// Rows waiting for their program, with no live binding: live on a family parent that is live (stage 5d), else on the
		// proxy once it is built and published (stage 5c).
		if (m_proxyProgram != UINT32_MAX && !m_rowProxies.empty()) {
			Program& proxy = *m_programs[m_proxyProgram];
			const bool proxyReady = proxy.pipeline.Ready() && published(static_cast<MaterialCompileFlags>(proxy.key));
			{
				uint32_t made = 0;
				uint32_t onParents = 0;
				for (const auto& [row, proxyRow] : m_rowProxies) {
					if (m_liveRows.contains(row)) continue;
					const auto target = m_rowInstances.find(row);
					const auto family = m_rowFamilies.find(row);
					if (target != m_rowInstances.end() && family != m_rowFamilies.end()) {
						if (const uint32_t parent = FindFamilyParent(target->second.program, false); parent != UINT32_MAX) {
							if (const auto instance = MakeFamilyInstance(parent, family->second)) {
								MoveLiveRow(row, AddInstance(parent, *instance, FamilyResolve(parent, family->second)), parent);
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
			if (it->program == m_proxyProgram || !program.pipeline.Ready() || !published(static_cast<MaterialCompileFlags>(program.key))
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
			if (!program.live) spdlog::info("Material programs: {} live in bin {}", program.name, program.bin);
			m_programs[it->program]->live = true;
			// Its streamed textures hold their bootstrap mip until a footprint reaches streaming: readiness waits for it (D12).
			if (it->instanceRow < m_instances.Rows().size()) {
				const auto& instance = m_instances.Rows()[it->instanceRow];
				const auto& spans = m_instances.Spans();
				bool streamed = false;
				for (size_t role = 0; role < program.feedback.roles.size(); ++role) {
					const size_t span = size_t{ instance.spanOffset } + role;
					streamed |= span < spans.size() && spans[span].streamingTextureID != 0u;
				}
				if (streamed) {
					m_awaitingFootprint[it->instanceRow] = { m_footprintRequestSequence + 1u, 0u };
					m_awaitingFootprintCount.store(static_cast<uint32_t>(m_awaitingFootprint.size()), std::memory_order_release);
				}
			}
			ReportDisplacementTextures(it->instanceRow, it->program);
			ReleaseInstanceUse(it->instanceRow); // the pending binding's
			it = m_pending.erase(it);
			m_dirty = true;
		}
		// Coalescing (stage 5d): the last pixel counts read back, and the rows of coalesced programs moved to their parents.
		Coalesce();
		// Forward/AVBOIT (stage 6): blended programs' buckets.
		CommitForwardBuckets(buckets);
		// Whether a live program stores 4-closure pixels (the specular IBL's class 5 draw, stochastic's wide class).
		bool fourClosures = false;
		for (const auto& program : m_programs) fourClosures |= !program->retired && program->live && program->closures > 3u;
		g_fourClosures.store(fourClosures, std::memory_order_release);
		PublishPathTracePrograms();
		{
			const Stats stats = GetStats();
			std::scoped_lock lock(g_lastStatsMutex);
			g_lastStats = stats;
		}
		Upload();

		// The pool: grown to the demand of the last frame read back.
		const uint64_t demand = m_demand->load(std::memory_order_acquire);
		const uint32_t capacity = m_recordPool->Capacity();
		// A frame asks for at most a high-preset record per pixel: under 2^30 words (4 GiB) even at 3840x2160 with the largest
		// records. A larger demand is not a frame's; it is refused and reported rather than allocated.
		constexpr uint64_t kMaxPlausibleDemand = uint64_t{ 1 } << 30u;
		if (demand > kMaxPlausibleDemand) {
			if (!m_reportedBadDemand) {
				spdlog::error("Material programs: record cursor read back {} words (0x{:x}), more than any frame asks for; the pool "
					"is not grown", demand, demand);
				m_reportedBadDemand = true;
			}
		} else if (demand > capacity) {
			const uint32_t words = ::materials::surface::RecordPoolWordsFor(demand);
			m_recordPool->Resize(words);
			spdlog::info("Material programs: record pool grown to {} words ({:.2f} MB) for a demand of {} words", words,
				words * 4.0 / (1024.0 * 1024.0), demand);
		}
		// One readback at a time, every 8 commits; one not answered in 16 is asked again (see the footprints below).
		++m_commitsSinceReadback;
		if (m_commitsSinceReadback >= 16u) m_readbackInFlight->store(false, std::memory_order_release);
		if (m_commitsSinceReadback >= 8u) RequestDemandReadback();

		// Coalescing (stage 5d): the next pixel count readback is 8 commits on.
		++m_commitsSincePixelReadback;
		if (m_commitsSincePixelReadback >= 16u) m_pixelReadback->inFlight.store(false, std::memory_order_release);
		if (m_commitsSincePixelReadback >= 8u) RequestPixelCountReadback();

		// Footprint feedback: what the last readback found goes to the sink; the next readback is 8 commits on. One not answered
		// in 16 commits is asked again (an answer normally takes 3 or 4): the first request after a graph rebuild can wait seconds
		// for its answer, and new rows' textures stay at their bootstrap mip until one comes (D12). A late answer is still used.
		ReportFootprints();
		++m_commitsSinceFootprintReadback;
		if (m_commitsSinceFootprintReadback >= 16u) m_footprintReadback->inFlight.store(false, std::memory_order_release);
		if (m_commitsSinceFootprintReadback >= 8u) RequestFootprintReadback();

		// Old-path counters (stage 14a): the same cadence.
		TakeOldPathCounters();
		++m_commitsSinceOldPathReadback;
		++m_commitsInOldPathWindow;
		if (m_commitsSinceOldPathReadback >= 16u) m_oldPathReadback->inFlight.store(false, std::memory_order_release);
		if (m_commitsSinceOldPathReadback >= 8u) RequestOldPathReadback();
	}

	void BrMaterialProgramTable::ReportDisplacementTextures(uint32_t instanceRow, uint32_t programIndex) {
		// The dicer evaluates displacement at points with zero gradients (clodProgramDisplacement.hlsli), so it reads the top mip of
		// the height's resident window. Until a footprint arrives that window is the bootstrap mip, and the surface dices flat
		// (Materials_Cutover.md D13). The program's static metadata says which roles its displacement slice reads; their
		// textures are asked for at their finest now. The readback's footprints take over at the next policy ticks, and the
		// window comes down to the screen's demand after streaming's downgrade wait.
		if (!m_footprintSink || programIndex >= m_programs.size() || instanceRow >= m_instances.Rows().size()) return;
		const Program& program = *m_programs[programIndex];
		if (program.displacementCase == 0u || !program.binding.program) return;
		const auto& spans = m_instances.Spans();
		const uint32_t spanOffset = m_instances.Rows()[instanceRow].spanOffset;
		std::vector<std::pair<uint32_t, float>> reports;
		for (const slab::mg::ProgramSlice& slice : program.binding.program->slices) {
			if (slice.output != slab::mg::SliceOutput::Displacement || !slice.present) continue;
			for (const uint32_t role : slice.roles) {
				const size_t span = size_t{ spanOffset } + role;
				if (span < spans.size() && spans[span].streamingTextureID != 0u) reports.emplace_back(spans[span].streamingTextureID, kFinestFootprint);
			}
		}
		if (!reports.empty()) m_footprintSink(reports);
	}

	void BrMaterialProgramTable::RequestOldPathReadback() {
		auto* service = br::GetReadbackCaptureService();
		if (!service) return;
		if (m_oldPathReadback->inFlight.exchange(true)) return;
		m_commitsSinceOldPathReadback = 0;
		service->RequestReadbackCaptureAfterGraph(m_oldPathCounters.get(), {}, [readback = m_oldPathReadback](ReadbackCaptureResult&& result) {
			{
				std::scoped_lock lock(readback->mutex);
				readback->words.resize(result.data.size() / sizeof(uint32_t));
				if (!readback->words.empty()) std::memcpy(readback->words.data(), result.data.data(), readback->words.size() * sizeof(uint32_t));
				readback->fresh = true;
			}
			readback->inFlight.store(false, std::memory_order_release);
		});
	}

	void BrMaterialProgramTable::NoteOldPathPeak() {
		auto& p = m_oldPathPeak;
		const auto& o = m_oldPath;
		p.mainPixels = (std::max)(p.mainPixels, o.mainPixels);
		p.voxelPixels = (std::max)(p.voxelPixels, o.voxelPixels);
		p.reyesPixels = (std::max)(p.reyesPixels, o.reyesPixels);
		p.terrainPixels = (std::max)(p.terrainPixels, o.terrainPixels);
		p.forward = (std::max)(p.forward, o.forward);
		p.deepVisibility = (std::max)(p.deepVisibility, o.deepVisibility);
		p.rayHits = (std::max)(p.rayHits, o.rayHits);
		p.rayHitsTerrain = (std::max)(p.rayHitsTerrain, o.rayHitsTerrain);
		p.pathHits = (std::max)(p.pathHits, o.pathHits);
		p.pathHitsTerrain = (std::max)(p.pathHitsTerrain, o.pathHitsTerrain);
		p.frames = (std::max)(p.frames, o.frames);
		const bool content = (o.mainPixels | o.voxelPixels | o.reyesPixels | o.forward | o.deepVisibility | o.rayHits | o.pathHits) != 0u;
		if (content && !m_loggedFirstOldPath) {
			m_loggedFirstOldPath = true;
			spdlog::warn("Material programs (old path): first non-terrain work: bin pixels main {}, voxel {}, Reyes {}; over {} frames: "
				"forward {}, deep visibility {}, reflection hits {}, path tracer hits {}", o.mainPixels, o.voxelPixels, o.reyesPixels,
				o.frames, o.forward, o.deepVisibility, o.rayHits, o.pathHits);
		}
	}

	void BrMaterialProgramTable::TakeOldPathCounters() {
		std::vector<uint32_t> words;
		{
			std::scoped_lock lock(m_oldPathReadback->mutex);
			if (!m_oldPathReadback->fresh) return;
			m_oldPathReadback->fresh = false;
			words.swap(m_oldPathReadback->words);
		}
		// The words go back to 0: the next readback holds what ran after this (oldPathCounters.hlsli's order).
		m_oldPathCounters->ReplaceData(std::vector<uint32_t>(kOldPathCounterWords, 0u));
		words.resize(kOldPathCounterWords, 0u);
		m_oldPath.forward = words[0];
		m_oldPath.deepVisibility = words[1];
		m_oldPath.rayHits = words[2];
		m_oldPath.rayHitsTerrain = words[3];
		m_oldPath.pathHits = words[4];
		m_oldPath.pathHitsTerrain = words[5];
		m_oldPath.frames = m_commitsInOldPathWindow;
		m_commitsInOldPathWindow = 0;
		NoteOldPathPeak();
		// Logged when the counts change, at most every 5 s.
		auto comparable = m_oldPath;
		comparable.frames = m_loggedOldPath.frames;
		const auto now = std::chrono::steady_clock::now();
		if (comparable == m_loggedOldPath || now - m_lastOldPathLog < std::chrono::seconds(5)) return;
		m_loggedOldPath = m_oldPath;
		m_lastOldPathLog = now;
		const auto& o = m_oldPath;
		spdlog::info("Material programs (old path): bin pixels main {}, voxel {}, Reyes {}, terrain {}; over {} frames: forward {}, deep "
			"visibility {}, reflection hits {} (terrain {}), path tracer hits {} (terrain {})", o.mainPixels, o.voxelPixels, o.reyesPixels,
			o.terrainPixels, o.frames, o.forward, o.deepVisibility, o.rayHits, o.rayHitsTerrain, o.pathHits, o.pathHitsTerrain);
	}

	void BrMaterialProgramTable::CommitForwardBuckets(const RasterBuckets& buckets) {
		// The published buckets' flags, for the remap's skinned key (clodHostMaterial.hlsli).
		if (!std::ranges::equal(buckets.publishedBuckets, m_publishedBucketFlags)) {
			m_publishedBucketFlags.assign(buckets.publishedBuckets.begin(), buckets.publishedBuckets.end());
			std::vector<uint32_t> flags(std::max<size_t>(m_publishedBucketFlags.size(), 64u), 0u);
			std::ranges::copy(m_publishedBucketFlags, flags.begin());
			m_bucketFlags->ReplaceData(std::move(flags));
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
						spdlog::info("Material programs: {} draws forward in raster bucket {}{}", program->name, bucket, key == 1u ? " (skinned)" : "");
					forward.bucket = bucket;
					m_dirty = true;
				}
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

	uint32_t BrMaterialProgramTable::FindFamilyParent(uint32_t programIndex, bool live) const {
		if (programIndex >= m_programs.size()) return UINT32_MAX;
		const Program& child = *m_programs[programIndex];
		if (!child.InFamily() || child.displacementCase != 0u) return UINT32_MAX;
		const slab::mg::ProgramFamily& family = child.binding.program->family;
		uint32_t best = UINT32_MAX;
		int bestExtra = 0;
		uint64_t bestHash = 0;
		for (uint32_t q = 0; q < m_programs.size(); ++q) {
			const Program& parent = *m_programs[q];
			if (q == programIndex || q == m_proxyProgram || parent.retired || !parent.live || parent.coalescedInto != UINT32_MAX) continue;
			if (!parent.InFamily() || parent.displacementCase != 0u) continue;
			const slab::mg::ProgramFamily& parentFamily = parent.binding.program->family;
			if (parentFamily.id != family.id || (family.presentMask & ~parentFamily.presentMask) != 0u) continue;
			bool covered = true;
			for (size_t v = 0; v < child.geometryVariants.size() && live; ++v) covered &= !child.geometryVariants[v].live || parent.geometryVariants[v].live;
			if (!covered) continue;
			const int extra = std::popcount(parentFamily.presentMask & ~family.presentMask);
			const uint64_t hash = parent.binding.program->hash.value;
			if (best == UINT32_MAX || extra < bestExtra || (extra == bestExtra && hash < bestHash)) {
				best = q;
				bestExtra = extra;
				bestHash = hash;
			}
		}
		return best;
	}

	std::optional<slab::mg::Instance> BrMaterialProgramTable::MakeFamilyInstance(uint32_t parent, const RowFamily& family) const {
		const slab::mg::Program& program = *m_programs[parent]->binding.program;
		const slab::mg::ConstantLayout& layout = program.Constants();
		// The layouts nest (Materials_Fit.md §9): the parent's slots sit at the family's offsets, so its block is the family
		// block's first bytes.
		if (family.block.size() < layout.size) return std::nullopt;
		slab::mg::Instance instance;
		instance.program = program.hash;
		instance.block.assign(family.block.begin(), family.block.begin() + layout.size);
		instance.values = slab::mg::DecodeConstantBlock(layout, instance.block);
		instance.bindings.reserve(program.roles.size());
		for (const slab::mg::BindingRole& role : program.roles) {
			if (role.familyRole >= family.bindings.size()) return std::nullopt;
			instance.bindings.push_back(family.bindings[role.familyRole]);
		}
		return instance;
	}

	::materials::ResolveProgramTexture BrMaterialProgramTable::FamilyResolve(uint32_t parent, const RowFamily& family) const {
		std::vector<::materials::ProgramTextureBinding> textures;
		for (const slab::mg::BindingRole& role : m_programs[parent]->binding.program->roles) {
			textures.push_back(role.familyRole < family.textures.size() ? family.textures[role.familyRole] : ::materials::ProgramTextureBinding{});
		}
		return [textures = std::move(textures)](uint32_t role, const slab::mg::RoleBinding&) {
			return role < textures.size() ? textures[role] : ::materials::ProgramTextureBinding{};
		};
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
		service->RequestReadbackCaptureAfterGraph(m_pixelCounts.get(), {}, [readback = m_pixelReadback](ReadbackCaptureResult&& result) {
			{
				std::scoped_lock lock(readback->mutex);
				readback->words.resize(result.data.size() / sizeof(uint32_t));
				if (!readback->words.empty()) std::memcpy(readback->words.data(), result.data.data(), readback->words.size() * sizeof(uint32_t));
				readback->fresh = true;
			}
			readback->inFlight.store(false, std::memory_order_release);
		});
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
		// Old-path bin pixels (stage 14a): every active bin that is not a program's, by its geometry, terrain apart.
		if (m_activeBins) {
			m_oldPath.mainPixels = m_oldPath.voxelPixels = m_oldPath.reyesPixels = m_oldPath.terrainPixels = 0u;
			for (const auto& [bin, key] : m_activeBins()) {
				if ((key & kMaterialProgramBinFlag) != 0u) continue;
				const uint32_t pixels = pixelsOf(bin);
				if ((key & MaterialCompileTerrain) != 0u) m_oldPath.terrainPixels += pixels;
				else if ((key & MaterialCompileVoxel) != 0u) m_oldPath.voxelPixels += pixels;
				else if ((key & MaterialCompileClodReyesPatch) != 0u) m_oldPath.reyesPixels += pixels;
				else m_oldPath.mainPixels += pixels;
			}
			NoteOldPathPeak();
		}
		// A program's pixels: its bin's and its geometry variants'.
		uint32_t programBinsWithPixels = 0;
		for (auto& program : m_programs) {
			if (program->retired) continue;
			program->pixels = pixelsOf(program->bin);
			programBinsWithPixels += program->pixels != 0u ? 1u : 0u;
			for (const auto& variant : program->geometryVariants) {
				const uint32_t pixels = pixelsOf(variant.bin);
				program->pixels += variant.bin != UINT32_MAX ? pixels : 0u;
				programBinsWithPixels += variant.bin != UINT32_MAX && pixels != 0u ? 1u : 0u;
			}
			// A parent retired (its last instance gone): the child's rows stay on their own program.
			if (program->coalescedInto != UINT32_MAX && m_programs[program->coalescedInto]->retired) program->coalescedInto = UINT32_MAX;
		}
		const uint32_t threshold = CoalescePixels();
		const bool all = CoalesceAllForTest();
		if (threshold != 0u || all) {
			// Larger members first, so a smaller one finds a parent that is not itself coalesced.
			std::vector<uint32_t> order;
			std::vector<bool> isParent(m_programs.size(), false);
			for (uint32_t p = 0; p < m_programs.size(); ++p) {
				const Program& program = *m_programs[p];
				if (program.coalescedInto != UINT32_MAX) isParent[program.coalescedInto] = true;
				if (p == m_proxyProgram || program.retired || !program.live || !program.InFamily() || program.displacementCase != 0u) continue;
				if (program.coalescedInto == UINT32_MAX) order.push_back(p);
			}
			std::ranges::stable_sort(order, [&](uint32_t a, uint32_t b) {
				return std::popcount(m_programs[a]->binding.program->family.presentMask) > std::popcount(m_programs[b]->binding.program->family.presentMask);
			});
			for (const uint32_t p : order) {
				Program& program = *m_programs[p];
				const bool under = all || (program.pixels != 0u && program.pixels < threshold);
				program.smallReadbacks = under ? program.smallReadbacks + 1u : 0u;
				if (program.smallReadbacks < (all ? 1u : 2u) || isParent[p]) continue;
				const uint32_t parent = FindFamilyParent(p, true);
				if (parent == UINT32_MAX) continue;
				program.coalescedInto = parent;
				isParent[parent] = true;
				spdlog::info("Material programs: {} ({} pixels) coalesced into {} ({} pixels)", program.name, program.pixels,
					m_programs[parent]->name, m_programs[parent]->pixels);
			}
		}
		// The live rows of coalesced programs move to their parents.
		std::vector<uint32_t> rows;
		for (const auto& [row, instanceRow] : m_liveRows) {
			const uint32_t program = m_instances.Rows()[instanceRow].program;
			if (program < m_programs.size() && m_programs[program]->coalescedInto != UINT32_MAX) rows.push_back(row);
		}
		uint32_t moved = 0;
		for (const uint32_t row : rows) {
			const uint32_t program = m_instances.Rows()[m_liveRows[row]].program;
			const auto family = m_rowFamilies.find(row);
			const auto target = m_rowInstances.find(row);
			if (family == m_rowFamilies.end() || target == m_rowInstances.end() || target->second.program != program) continue;
			const uint32_t parent = m_programs[program]->coalescedInto;
			const auto instance = MakeFamilyInstance(parent, family->second);
			if (!instance) continue;
			MoveLiveRow(row, AddInstance(parent, *instance, FamilyResolve(parent, family->second)), parent);
			++moved;
		}
		// What the bins hold (P1): bins with pixels, program bins among them, near-empty ones; logged on change.
		uint32_t binsWithPixels = 0;
		uint32_t nearEmpty = 0;
		for (const uint32_t pixels : counts) {
			binsWithPixels += pixels != 0u ? 1u : 0u;
			nearEmpty += pixels != 0u && pixels < 64u ? 1u : 0u;
		}
		uint32_t coalesced = 0;
		for (const auto& program : m_programs) coalesced += !program->retired && program->coalescedInto != UINT32_MAX ? 1u : 0u;
		const std::array<uint32_t, 4> key{ binsWithPixels, programBinsWithPixels, nearEmpty, coalesced };
		if (key != m_loggedPixelKey || moved != 0u) {
			m_loggedPixelKey = key;
			spdlog::info("Material programs: {} bins with pixels ({} program bins, {} under 64 pixels); {} programs coalesced, {} rows moved "
				"to a parent", binsWithPixels, programBinsWithPixels, nearEmpty, coalesced, moved);
			// The family members, for the bin count before and after coalescing.
			for (uint32_t p = 0; p < m_programs.size(); ++p) {
				const Program& program = *m_programs[p];
				if (program.retired || !program.live || p == m_proxyProgram) continue;
				const auto& family = program.binding.program->family;
				spdlog::info("Material programs:   {} family {:016x} mask {:03x} pixels {}{}", program.name, program.InFamily() ? family.id : 0u,
					program.InFamily() ? family.presentMask : 0u, program.pixels,
					program.coalescedInto != UINT32_MAX ? " -> " + m_programs[program.coalescedInto]->name : std::string());
			}
		}
	}

	void BrMaterialProgramTable::RequestFootprintReadback() {
		auto* service = br::GetReadbackCaptureService();
		if (!service || !m_footprintSink) return;
		if (m_footprintReadback->inFlight.exchange(true)) return;
		m_commitsSinceFootprintReadback = 0;
		const uint64_t sequence = ++m_footprintRequestSequence;
		service->RequestReadbackCaptureAfterGraph(m_footprints.get(), {}, [readback = m_footprintReadback, sequence](ReadbackCaptureResult&& result) {
			{
				std::scoped_lock lock(readback->mutex);
				readback->answeredSequence = sequence;
				readback->words.resize(result.data.size() / sizeof(uint32_t));
				if (!readback->words.empty()) std::memcpy(readback->words.data(), result.data.data(), readback->words.size() * sizeof(uint32_t));
				readback->fresh = true;
			}
			readback->inFlight.store(false, std::memory_order_release);
		});
	}

	void BrMaterialProgramTable::ReportFootprints() {
		std::vector<uint32_t> words;
		uint64_t answered = 0;
		{
			std::scoped_lock lock(m_footprintReadback->mutex);
			if (!m_footprintReadback->fresh) return;
			m_footprintReadback->fresh = false;
			words.swap(m_footprintReadback->words);
			answered = m_footprintReadback->answeredSequence;
		}
		// Rows waiting for their first footprint (AwaitingFootprintRows): settled once the sink has the reports. A row is done when
		// an answer to a request made after it went live shows it, after two such answers without it, or when it is unused.
		std::vector<uint32_t> reportedRows;
		const auto settleAwaiting = [&] {
			for (auto it = m_awaitingFootprint.begin(); it != m_awaitingFootprint.end();) {
				const uint32_t row = it->first;
				const bool unused = row >= m_instanceUses.size() || m_instanceUses[row] == 0u;
				const bool counts = answered >= it->second.firstSequence;
				const bool seen = counts && std::ranges::find(reportedRows, row) != reportedRows.end();
				if (counts && !seen) ++it->second.misses;
				if (unused || seen || it->second.misses >= 2u) it = m_awaitingFootprint.erase(it);
				else ++it;
			}
			m_awaitingFootprintCount.store(static_cast<uint32_t>(m_awaitingFootprint.size()), std::memory_order_release);
		};
		// The words go back to empty: the next readback holds only what was evaluated after this.
		m_footprints->ReplaceData(std::vector<uint32_t>(m_footprintWords, slab::mg::kFootprintNone));
		if (!m_footprintSink) {
			settleAwaiting();
			return;
		}
		std::vector<std::pair<uint32_t, float>> reports;
		const auto& rows = m_instances.Rows();
		const auto& spans = m_instances.Spans();
		const uint32_t instanceRows = static_cast<uint32_t>(std::min<size_t>(rows.size(), words.size() / kFootprintBases));
		for (uint32_t r = 0; r < instanceRows; ++r) {
			if (r >= m_instanceUses.size() || m_instanceUses[r] == 0u) continue;
			const uint32_t* base = words.data() + size_t{ r } * kFootprintBases;
			float finest = std::numeric_limits<float>::infinity();
			for (uint32_t b = 0; b < kFootprintBases; ++b) {
				if (base[b] != slab::mg::kFootprintNone && base[b] != 0u) finest = std::min(finest, slab::mg::DecodeFootprint(base[b]));
			}
			if (!std::isfinite(finest)) continue;
			reportedRows.push_back(r);
			const uint32_t programIndex = rows[r].program;
			if (programIndex >= m_programs.size()) continue;
			const slab::mg::FeedbackPlan& plan = m_programs[programIndex]->feedback;
			const std::vector<float>* offsets = r < m_instanceFeedbackOffsets.size() ? &m_instanceFeedbackOffsets[r] : nullptr;
			for (uint32_t role = 0; role < plan.roles.size(); ++role) {
				const size_t span = size_t{ rows[r].spanOffset } + role;
				if (span >= spans.size() || spans[span].streamingTextureID == 0u) continue;
				const slab::mg::RoleFeedback& f = plan.roles[role];
				float footprint = finest;
				if (f.base < kFootprintBases && base[f.base] != slab::mg::kFootprintNone && base[f.base] != 0u) {
					footprint = slab::mg::DecodeFootprint(base[f.base]);
					if (offsets && role < offsets->size()) footprint += (*offsets)[role];
				}
				reports.emplace_back(spans[span].streamingTextureID, footprint);
			}
		}
		if (!reports.empty()) m_footprintSink(reports);
		settleAwaiting();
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
		// Rows the classification may read: the binding table's, written whole.
		const uint32_t rows = static_cast<uint32_t>(m_bindingWords.size() / 2u);
		if (!m_bindingWords.empty()) {
			std::vector<BindingEntry> entries(std::max<size_t>(rows, 1024u));
			std::vector<DisplacementEntry> displacement(entries.size());
			std::vector<ForwardBucketEntry> forwardBuckets(entries.size());
			std::vector<uint32_t> rayHitBins(entries.size(), UINT32_MAX);
			uint32_t forwardLive = 0;
			uint32_t rayHitLive = 0;
			// The cases of the dispatch the displacing passes run (stage 4c2).
			std::vector<uint32_t> activeCases;
			{
				auto& displacements = Displacements();
				std::scoped_lock lock(displacements.mutex);
				if (const auto found = displacements.made.find(m_activeDisplacementDispatch); found != displacements.made.end())
					activeCases = found->second->cases;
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
			const auto& instanceRows = m_instances.Rows();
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
				// dicing (clodHostDisplacement.hlsli) and the fetch (materials_program_pixel.hlsli) read the same entry.
				const uint32_t caseId = m_programs[programIndex]->displacementCase;
				if (caseId != 0u && variants[0].live && std::ranges::binary_search(activeCases, caseId)) {
					displacement[row] = { caseId, entry.instance - 1u };
					++displacementLive;
				}
			}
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
			m_bindings->ReplaceData(std::move(entries));
			m_displacement->ReplaceData(std::move(displacement));
			m_forwardBuckets->ReplaceData(std::move(forwardBuckets));
			m_rayHitBins->ReplaceData(std::move(rayHitBins));
			m_rayHitLiveRows = rayHitLive;
		}
		{
			uint32_t proxyRows = 1024u;
			for (const auto& [row, proxyRow] : m_rowProxies) proxyRows = (std::max)(proxyRows, row + 1u);
			std::vector<uint32_t> proxies(proxyRows, 0u);
			for (const auto& [row, proxyRow] : m_rowProxies) proxies[row] = proxyRow + 1u;
			m_proxyRows->ReplaceData(std::move(proxies));
		}
		m_binRecordWordsBuffer->ReplaceData(m_binRecordWords);
		if (!m_instances.Rows().empty()) m_rows->ReplaceData(m_instances.Rows());
		if (!m_instances.Constants().empty()) {
			std::vector<Row16> constants(m_instances.Constants().size() / 16u);
			std::memcpy(constants.data(), m_instances.Constants().data(), constants.size() * sizeof(Row16));
			m_constants->ReplaceData(std::move(constants));
		}
		if (!m_instances.Spans().empty()) m_spans->ReplaceData(m_instances.Spans());
		// The footprint words cover every instance row (reports of the old size are dropped with the resize).
		if (const uint32_t words = static_cast<uint32_t>(m_instances.Rows().size()) * kFootprintBases; words > m_footprintWords) {
			m_footprintWords = std::max(words, m_footprintWords * 2u);
			m_footprints->Resize(m_footprintWords);
			m_footprints->ReplaceData(std::vector<uint32_t>(m_footprintWords, slab::mg::kFootprintNone));
		}
		UploadDynamicRecords();
		g_bindingRows.store(rows, std::memory_order_release);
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
		if (value) {
			m_instanceValues[objectId][slot] = *value;
		} else if (auto it = m_instanceValues.find(objectId); it != m_instanceValues.end()) {
			it->second.erase(slot);
			if (it->second.empty()) m_instanceValues.erase(it);
		}
		m_dirty = true;
	}

	namespace {
		// The record of `layout` holding those of `values` it has a slot for; empty when it has none of them.
		std::vector<std::array<uint32_t, 4>> PackValues(const slab::mg::ConstantLayout& layout, const std::map<std::string, std::array<float, 4>>& values) {
			std::vector<std::optional<slab::mg::Value>> slots(layout.slots.size());
			bool any = false;
			for (size_t s = 0; s < layout.slots.size(); ++s) {
				const auto value = values.find(layout.slots[s].name);
				if (value == values.end()) continue;
				const std::array<float, 4>& v = value->second;
				slab::mg::Value encoded = slab::mg::Value::Of(layout.slots[s].type);
				for (size_t k = 0; k < 4; ++k) encoded.f[k] = v[k];
				encoded.i = static_cast<int32_t>(v[0]);
				encoded.b = v[0] != 0.0f;
				slots[s] = std::move(encoded);
				any = true;
			}
			if (!any) return {};
			return ::materials::PackDynamicRecord(layout, slots);
		}
	} // namespace

	void BrMaterialProgramTable::UploadDynamicRecords() {
		// Per-frame records: one per instance row that a material row with dynamic values binds (live, target or pending), in that
		// program's per-frame layout. Per-instance records: one per object with values and program with any of those slots, found
		// through the (object, program) table. Both share the Dynamic pool and are rebuilt whole: records are small and change
		// only when a controller sets a value.
		const uint32_t instanceRows = static_cast<uint32_t>(m_instances.Rows().size());
		std::vector<uint32_t> offsets(std::max<uint32_t>(instanceRows, 64u), UINT32_MAX);
		std::vector<Row16> pool(1u);
		const auto append = [&](const std::vector<std::array<uint32_t, 4>>& record) {
			const uint32_t first = static_cast<uint32_t>(pool.size());
			for (const auto& row : record) pool.push_back({ row[0], row[1], row[2], row[3] });
			return first;
		};
		const auto pack = [&](uint32_t materialRow, uint32_t instanceRow) {
			if (instanceRow >= instanceRows || offsets[instanceRow] != UINT32_MAX) return;
			const auto values = m_dynamicValues.find(materialRow);
			if (values == m_dynamicValues.end()) return;
			const uint32_t programIndex = m_instances.Rows()[instanceRow].program;
			if (programIndex >= m_programs.size()) return;
			const auto record = PackValues(m_programs[programIndex]->dynamicLayout, values->second);
			if (!record.empty()) offsets[instanceRow] = append(record);
		};
		if (!m_dynamicValues.empty()) {
			for (const auto& [materialRow, instanceRow] : m_liveRows) pack(materialRow, instanceRow);
			for (const auto& [materialRow, target] : m_rowInstances) pack(materialRow, target.instanceRow);
			for (const PendingBinding& pending : m_pending) {
				for (uint32_t materialRow : pending.materialRows) pack(materialRow, pending.instanceRow);
			}
		}
		std::vector<::materials::InstanceRecordKey> keys;
		for (const auto& [objectId, values] : m_instanceValues) {
			for (uint32_t programIndex = 0; programIndex < m_programs.size(); ++programIndex) {
				const Program& program = *m_programs[programIndex];
				if (program.retired || program.instanceLayout.slots.empty()) continue;
				const auto record = PackValues(program.instanceLayout, values);
				if (!record.empty()) keys.push_back({ objectId, programIndex, append(record) });
			}
		}
		const auto table = ::materials::BuildInstanceRecordTable(keys);
		std::vector<Row16> tableRows(table.size());
		for (size_t i = 0; i < table.size(); ++i) tableRows[i] = { table[i][0], table[i][1], table[i][2], table[i][3] };
		m_dynamicOffsets->ReplaceData(std::move(offsets));
		m_dynamic->ReplaceData(std::move(pool));
		m_instanceRecords->ReplaceData(std::move(tableRows));
	}

	void BrMaterialProgramTable::RequestDemandReadback() {
		auto* service = br::GetReadbackCaptureService();
		if (!service) return;
		if (m_readbackInFlight->exchange(true)) return;
		m_commitsSinceReadback = 0;
		service->RequestReadbackCaptureAfterGraph(m_recordCursor.get(), {},
			[demand = m_demand, inFlight = m_readbackInFlight](ReadbackCaptureResult&& result) {
				if (result.data.size() >= sizeof(uint32_t)) {
					uint32_t words = 0;  // cursor[0]: the words the frame's program pixels asked for
					std::memcpy(&words, result.data.data(), sizeof(words));
					demand->store(words, std::memory_order_release);
				}
				inFlight->store(false, std::memory_order_release);
			});
	}

} // namespace br::render
