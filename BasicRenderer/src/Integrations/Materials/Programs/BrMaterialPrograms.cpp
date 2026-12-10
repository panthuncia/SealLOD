#include "Integrations/Materials/Programs/BrMaterialPrograms.h"

#include <algorithm>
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
		};
		ProgramDefinesRegistry& Registry() {
			static ProgramDefinesRegistry registry;
			return registry;
		}
		std::atomic<uint32_t> g_bindingRows{ 0 };
		std::atomic<bool> g_fourClosures{ false };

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
		// The Reyes patch and voxel variants (stage 3f), made when classification asks for them.
		struct GeometryVariant {
			uint64_t flag = 0;  // kMaterialProgramReyesPatchGeometry or kMaterialProgramVoxelGeometry
			uint32_t bin = UINT32_MAX;
			bool wanted = false;
			bool live = false;  // built and published: bindings name its bin
			org::modules::ModulePipeline pipeline;
		};
		std::array<GeometryVariant, 2> geometryVariants{ { { kMaterialProgramReyesPatchGeometry }, { kMaterialProgramVoxelGeometry } } };
		uint32_t displacementCase = 0; // its displacement case (stage 4c2), 0: it has no displacement output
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

	BrMaterialProgramTableStats LastBrMaterialProgramStats() {
		std::scoped_lock lock(g_lastStatsMutex);
		return g_lastStats;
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
		return defines;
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
		return ::materials::evaluation::ProgramBinDefines(written.includePath, source.ns);
	}

	uint32_t BrMaterialProgramBindingRows() { return g_bindingRows.load(std::memory_order_acquire); }
	bool BrMaterialProgramsHaveFourClosures() { return g_fourClosures.load(std::memory_order_acquire); }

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
		// No Reyes or voxel pixel asked for a program's variant yet.
		m_geometryVariantDemandWords = 64u;
		m_geometryVariantDemand = MakeTable<uint32_t>(m_geometryVariantDemandWords, program_res::GeometryVariantDemand, true);
		m_geometryVariantDemand->ReplaceData(std::vector<uint32_t>(m_geometryVariantDemandWords, 0u));
		m_geometryVariantDemandReadback = std::make_shared<WordsReadback>();
		// No row displaces through a program yet.
		m_displacement = MakeTable<DisplacementEntry>(1024u, program_res::Displacement);
		m_displacement->ReplaceData(std::vector<DisplacementEntry>(1024u));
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
		resources[program_res::GeometryVariantDemand] = m_geometryVariantDemand;
		resources[program_res::Displacement] = m_displacement;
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
			registry.defines[programIndex] = ::materials::evaluation::ProgramBinDefines(written.includePath, binding.source.ns);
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
		m_programs.push_back(std::move(program));
		m_programByKey.emplace(fileKey, programIndex);
		return programIndex;
	}

	std::string BrMaterialProgramTable::BindRow(const MaterialProgramBinding& binding, uint32_t materialRow, const ::materials::ResolveProgramTexture& resolve) {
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
				SetInstanceFeedback(found->second.instanceRow, programIndex, binding);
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
		SetInstanceFeedback(row, programIndex, binding);
		++m_programs[programIndex]->instances;
		m_programs[programIndex]->idleCommits = 0;
		return row;
	}

	void BrMaterialProgramTable::SetInstanceFeedback(uint32_t instanceRow, uint32_t programIndex, const MaterialProgramBinding& binding) {
		if (instanceRow >= m_instanceFeedbackOffsets.size()) m_instanceFeedbackOffsets.resize(instanceRow + 1u);
		m_instanceFeedbackOffsets[instanceRow] = slab::mg::FeedbackOffsets(*binding.program, binding.instance, m_programs[programIndex]->feedback);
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

	void BrMaterialProgramTable::UnbindRow(uint32_t materialRow) {
		DropPendingRow(materialRow);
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
		stats.displacementLiveRows = m_displacementLiveRows;
		stats.displacementDispatch = m_activeDisplacementDispatch;
		return stats;
	}

	void BrMaterialProgramTable::Commit(const std::function<unsigned(MaterialCompileFlags)>& acquireSlot,
		const std::function<void(MaterialCompileFlags)>& releaseSlot, const std::function<bool(MaterialCompileFlags)>& published) {
		// Programs with no instance for RetireIdleCommits() commits: their bin goes back to the registry and their pipeline is
		// dropped. A later binding of the same program makes a new entry (new index, new key), so no key is ever reused.
		for (auto& program : m_programs) {
			if (program->retired) continue;
			if (program->instances != 0u) {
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
		// Reyes and voxel variants classification asked for: their bins and pipelines; live once built and published.
		TakeGeometryVariantDemand();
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
		// Bindings whose program is built and whose bin the published state lists.
		for (auto it = m_pending.begin(); it != m_pending.end();) {
			const Program& program = *m_programs[it->program];
			if (!program.pipeline.Ready() || !published(static_cast<MaterialCompileFlags>(program.key))) {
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
			ReleaseInstanceUse(it->instanceRow); // the pending binding's
			it = m_pending.erase(it);
			m_dirty = true;
		}
		// Whether a live program stores 4-closure pixels (the specular IBL's class 5 draw, stochastic's wide class).
		bool fourClosures = false;
		for (const auto& program : m_programs) fourClosures |= !program->retired && program->live && program->closures > 3u;
		g_fourClosures.store(fourClosures, std::memory_order_release);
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
		// One readback at a time, every 8 commits; one never answered (a shutdown) is given up after 240.
		++m_commitsSinceReadback;
		if (m_commitsSinceReadback >= 240u) m_readbackInFlight->store(false, std::memory_order_release);
		if (m_commitsSinceReadback >= 8u) RequestDemandReadback();

		// Footprint feedback: what the last readback found goes to the sink; the next readback is 8 commits on.
		ReportFootprints();
		++m_commitsSinceFootprintReadback;
		if (m_commitsSinceFootprintReadback >= 240u) m_footprintReadback->inFlight.store(false, std::memory_order_release);
		if (m_commitsSinceFootprintReadback >= 8u) RequestFootprintReadback();
		++m_commitsSinceGeometryVariantDemandReadback;
		if (m_commitsSinceGeometryVariantDemandReadback >= 240u) m_geometryVariantDemandReadback->inFlight.store(false, std::memory_order_release);
		if (m_commitsSinceGeometryVariantDemandReadback >= 8u) RequestGeometryVariantDemandReadback();
	}

	void BrMaterialProgramTable::RequestGeometryVariantDemandReadback() {
		auto* service = br::GetReadbackCaptureService();
		if (!service) return;
		if (m_geometryVariantDemandReadback->inFlight.exchange(true)) return;
		m_commitsSinceGeometryVariantDemandReadback = 0;
		service->RequestReadbackCaptureAfterGraph(m_geometryVariantDemand.get(), {}, [readback = m_geometryVariantDemandReadback](ReadbackCaptureResult&& result) {
			{
				std::scoped_lock lock(readback->mutex);
				readback->words.resize(result.data.size() / sizeof(uint32_t));
				if (!readback->words.empty()) std::memcpy(readback->words.data(), result.data.data(), readback->words.size() * sizeof(uint32_t));
				readback->fresh = true;
			}
			readback->inFlight.store(false, std::memory_order_release);
		});
	}

	void BrMaterialProgramTable::TakeGeometryVariantDemand() {
		std::vector<uint32_t> words;
		{
			std::scoped_lock lock(m_geometryVariantDemandReadback->mutex);
			if (!m_geometryVariantDemandReadback->fresh) return;
			m_geometryVariantDemandReadback->fresh = false;
			words.swap(m_geometryVariantDemandReadback->words);
		}
		const auto& rows = m_instances.Rows();
		bool any = false;
		for (uint32_t r = 0; r < words.size() && r < rows.size(); ++r) {
			if (words[r] == 0u) continue;
			any = true;
			if (r >= m_instanceUses.size() || m_instanceUses[r] == 0u) continue;
			const uint32_t programIndex = rows[r].program;
			if (programIndex >= m_programs.size() || m_programs[programIndex]->retired) continue;
			for (uint32_t f = 0; f < 2u; ++f) {
				if ((words[r] & (1u << f)) != 0u) m_programs[programIndex]->geometryVariants[f].wanted = true;
			}
		}
		// Asked once is enough: the words go back to zero, so an instance row reused by another program starts clean.
		if (any) m_geometryVariantDemand->ReplaceData(std::vector<uint32_t>(m_geometryVariantDemandWords, 0u));
	}

	void BrMaterialProgramTable::RequestFootprintReadback() {
		auto* service = br::GetReadbackCaptureService();
		if (!service || !m_footprintSink) return;
		if (m_footprintReadback->inFlight.exchange(true)) return;
		m_commitsSinceFootprintReadback = 0;
		service->RequestReadbackCaptureAfterGraph(m_footprints.get(), {}, [readback = m_footprintReadback](ReadbackCaptureResult&& result) {
			{
				std::scoped_lock lock(readback->mutex);
				readback->words.resize(result.data.size() / sizeof(uint32_t));
				if (!readback->words.empty()) std::memcpy(readback->words.data(), result.data.data(), readback->words.size() * sizeof(uint32_t));
				readback->fresh = true;
			}
			readback->inFlight.store(false, std::memory_order_release);
		});
	}

	void BrMaterialProgramTable::ReportFootprints() {
		std::vector<uint32_t> words;
		{
			std::scoped_lock lock(m_footprintReadback->mutex);
			if (!m_footprintReadback->fresh) return;
			m_footprintReadback->fresh = false;
			words.swap(m_footprintReadback->words);
		}
		// The words go back to empty: the next readback holds only what was evaluated after this.
		m_footprints->ReplaceData(std::vector<uint32_t>(m_footprintWords, slab::mg::kFootprintNone));
		if (!m_footprintSink) return;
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
	}

	void BrMaterialProgramTable::Upload() {
		if (!m_dirty) return;
		m_dirty = false;
		// Rows the classification may read: the binding table's, written whole.
		const uint32_t rows = static_cast<uint32_t>(m_bindingWords.size() / 2u);
		if (!m_bindingWords.empty()) {
			std::vector<BindingEntry> entries(std::max<size_t>(rows, 1024u));
			std::vector<DisplacementEntry> displacement(entries.size());
			// The cases of the dispatch the displacing passes run (stage 4c2); none under the test switch.
			static const bool diceFixed = [] {
				char* value = nullptr;
				size_t length = 0;
				const bool set = _dupenv_s(&value, &length, "BR_TEST_REYES_DICE_FIXED") == 0 && value != nullptr && value[0] == '1';
				free(value);
				return set;
			}();
			std::vector<uint32_t> activeCases;
			if (!diceFixed) {
				auto& displacements = Displacements();
				std::scoped_lock lock(displacements.mutex);
				if (const auto found = displacements.made.find(m_activeDisplacementDispatch); found != displacements.made.end())
					activeCases = found->second->cases;
			}
			const auto& instanceRows = m_instances.Rows();
			uint32_t displacementLive = 0;
			for (uint32_t row = 0; row < rows; ++row) {
				BindingEntry& entry = entries[row];
				entry.instance = m_bindingWords[2u * row];
				entry.bin = m_bindingWords[2u * row + 1u];
				if (entry.instance == 0u || entry.instance - 1u >= instanceRows.size()) continue;
				const uint32_t programIndex = instanceRows[entry.instance - 1u].program;
				if (programIndex >= m_programs.size()) continue;
				const auto& variants = m_programs[programIndex]->geometryVariants;
				if (variants[0].live) entry.reyesBin = variants[0].bin;
				if (variants[1].live) entry.voxelBin = variants[1].bin;
				// Its displacement is live once the passes run a dispatch with its case and its Reyes fetch variant is live, so the
				// dicing (clodHostDisplacement.hlsli) and the fetch (materials_program_pixel.hlsli) read the same entry.
				const uint32_t caseId = m_programs[programIndex]->displacementCase;
				if (caseId != 0u && variants[0].live && std::ranges::binary_search(activeCases, caseId)) {
					displacement[row] = { caseId, entry.instance - 1u };
					++displacementLive;
				}
			}
			// Logged when the first rows go live and when the dispatch changes (streaming grows the count every few frames; the
			// stats carry it).
			if (displacementLive != 0u && (m_displacementLiveRows == 0u || m_loggedDisplacementDispatch != m_activeDisplacementDispatch)) {
				spdlog::info("Material programs: {} material rows displace through their program (dispatch {:016x})", displacementLive,
					m_activeDisplacementDispatch);
				m_loggedDisplacementDispatch = m_activeDisplacementDispatch;
			}
			m_displacementLiveRows = displacementLive;
			m_bindings->ReplaceData(std::move(entries));
			m_displacement->ReplaceData(std::move(displacement));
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
		// The geometry variant demand words too, one per instance row.
		if (const uint32_t words = static_cast<uint32_t>(m_instances.Rows().size()); words > m_geometryVariantDemandWords) {
			m_geometryVariantDemandWords = std::max(words, m_geometryVariantDemandWords * 2u);
			m_geometryVariantDemand->Resize(m_geometryVariantDemandWords);
			m_geometryVariantDemand->ReplaceData(std::vector<uint32_t>(m_geometryVariantDemandWords, 0u));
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
