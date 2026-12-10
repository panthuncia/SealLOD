#include "Integrations/Materials/Programs/BrMaterialPrograms.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <mutex>
#include <span>
#include <string>

#include <spdlog/spdlog.h>

#include <BasicRenderer/Assets/CachePaths.h>
#include <BasicRenderer/Diagnostics/ReadbackCaptures.h>
#include <Materials/MaterialEvaluation.h>
#include <Materials/MaterialProgramSources.h>
#include <Materials/Materials.h>
#include <Materials/SurfaceContract.h>

#include "Integrations/Materials/Evaluation/BrMaterialEvaluation.h"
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
	};

	std::vector<org::modules::PipelineShaderDefine> BrMaterialProgramDefines(uint64_t key) {
		if (!IsMaterialProgramBinKey(key)) return {};
		auto& registry = Registry();
		std::scoped_lock lock(registry.mutex);
		const uint64_t index = key & 0xFFFFFFFFull;
		return index < registry.defines.size() ? registry.defines[index] : std::vector<org::modules::PipelineShaderDefine>{};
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
			if (!it->is_regular_file() || !name.starts_with(L"p_") || file.extension() != L".hlsli") continue;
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

	uint32_t BrMaterialProgramBindingRows() { return g_bindingRows.load(std::memory_order_acquire); }
	bool BrMaterialProgramsHaveFourClosures() { return g_fourClosures.load(std::memory_order_acquire); }

	BrMaterialProgramTable::BrMaterialProgramTable()
		: m_demand(std::make_shared<std::atomic<uint64_t>>(0u)), m_readbackInFlight(std::make_shared<std::atomic<bool>>(false)) {
		m_bindings = MakeTable<BindingEntry>(1024u, "Materials::Programs::Bindings");
		m_rows = MakeTable<::materials::MaterialInstanceRow>(64u, "Materials::Programs::Rows");
		m_constants = MakeTable<Row16>(1024u, "Materials::Programs::Constants");
		m_spans = MakeTable<::materials::MaterialBindingSpanEntry>(256u, "Materials::Programs::Spans");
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
	}

	BrMaterialProgramTable::~BrMaterialProgramTable() = default;

	void BrMaterialProgramTable::AddResources(ResourceMap& resources) const {
		resources[program_res::Bindings] = m_bindings;
		resources[program_res::Rows] = m_rows;
		resources[program_res::Constants] = m_constants;
		resources[program_res::Spans] = m_spans;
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
			instanceRow = m_instances.Add(programIndex, *binding.program, binding.instance, binding.source, streams, resolve, false);
		} catch (const std::exception& e) {
			return e.what();
		}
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
		{
			auto& registry = Registry();
			std::scoped_lock lock(registry.mutex);
			if (registry.defines.size() <= programIndex) registry.defines.resize(programIndex + 1u);
			registry.defines[programIndex] = ::materials::evaluation::ProgramBinDefines(written.includePath, binding.source.ns);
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
				m_dirty = true;
				return {};
			}
			const uint32_t instanceRow = m_instances.Add(programIndex, *binding.program, binding.instance, binding.source, streams, resolve, false);
			DropPendingRow(materialRow);
			m_rowInstances[materialRow] = { programIndex, instanceRow };
			m_pending.push_back({ programIndex, instanceRow, { materialRow } });
		} catch (const std::exception& e) {
			return e.what();
		}
		m_dirty = true;
		return {};
	}

	void BrMaterialProgramTable::DropPendingRow(uint32_t materialRow) {
		for (auto it = m_pending.begin(); it != m_pending.end();) {
			std::erase(it->materialRows, materialRow);
			it = it->materialRows.empty() ? m_pending.erase(it) : it + 1;
		}
	}

	void BrMaterialProgramTable::UnbindRow(uint32_t materialRow) {
		if (m_rowInstances.erase(materialRow) == 0u) return;
		DropPendingRow(materialRow);
		if (2u * materialRow + 1u < m_bindingWords.size()) {
			m_bindingWords[2u * materialRow] = 0u;
			m_bindingWords[2u * materialRow + 1u] = 0u;
			m_dirty = true;
		}
	}

	BrMaterialProgramTable::Stats BrMaterialProgramTable::GetStats() const {
		Stats stats;
		stats.programs = static_cast<uint32_t>(m_programs.size());
		for (size_t row = 0; 2u * row < m_bindingWords.size(); ++row) {
			stats.liveRows += m_bindingWords[2u * row] != 0u ? 1u : 0u;
		}
		for (const PendingBinding& p : m_pending) stats.pendingRows += static_cast<uint32_t>(p.materialRows.size());
		return stats;
	}

	void BrMaterialProgramTable::Commit(const std::function<unsigned(MaterialCompileFlags)>& acquireSlot,
		const std::function<bool(MaterialCompileFlags)>& published) {
		// New programs: their bins, their records' size, their pipelines.
		for (auto& program : m_programs) {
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
			}
			spdlog::info("Material programs: {} live in bin {}", program.name, program.bin);
			if (program.closures > 3u) g_fourClosures.store(true, std::memory_order_release);
			it = m_pending.erase(it);
			m_dirty = true;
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
	}

	void BrMaterialProgramTable::Upload() {
		if (!m_dirty) return;
		m_dirty = false;
		// Rows the classification may read: the binding table's, written whole.
		const uint32_t rows = static_cast<uint32_t>(m_bindingWords.size() / 2u);
		if (!m_bindingWords.empty()) {
			std::vector<BindingEntry> entries(std::max<size_t>(rows, 1024u));
			for (uint32_t row = 0; row < rows; ++row) entries[row] = { m_bindingWords[2u * row], m_bindingWords[2u * row + 1u] };
			m_bindings->ReplaceData(std::move(entries));
		}
		m_binRecordWordsBuffer->ReplaceData(m_binRecordWords);
		if (!m_instances.Rows().empty()) m_rows->ReplaceData(m_instances.Rows());
		if (!m_instances.Constants().empty()) {
			std::vector<Row16> constants(m_instances.Constants().size() / 16u);
			std::memcpy(constants.data(), m_instances.Constants().data(), constants.size() * sizeof(Row16));
			m_constants->ReplaceData(std::move(constants));
		}
		if (!m_instances.Spans().empty()) m_spans->ReplaceData(m_instances.Spans());
		g_bindingRows.store(rows, std::memory_order_release);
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
