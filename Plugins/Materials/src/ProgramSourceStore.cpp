#include "Materials/ProgramSourceStore.h"

#include <algorithm>
#include <cstdlib>
#include <format>
#include <fstream>
#include <optional>
#include <iterator>
#include <sstream>
#include <system_error>

#include "SlabCore/MaterialGraphSerial.h"

namespace materials {

	namespace {
		// The set files of the builds before the program-set archive (OP9.7): deleted when the archive is written.
		constexpr const char *kRetiredSetFiles[] = { "displacement_set.txt", "coverage_set.txt", "resource_set.txt" };

		bool ReadFileBytes(const std::filesystem::path &file, std::string &bytes) {
			std::ifstream in(file, std::ios::binary);
			if (!in) return false;
			bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
			return true;
		}

		// Writes a file through a temporary and a rename, so a compile never reads a partial file. A file already holding the
		// bytes is left alone (generated files are named by their content).
		bool WriteFileAtomically(const std::filesystem::path &target, const std::string &bytes, std::string &error) {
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
	} // namespace

	uint32_t DisplacementCase(const slab::mg::GeneratedProgram &source) {
		// A slice a host can evaluate at a point: it reads one UV set, or none (a slice over positions or host nodes alone).
		if (!source.ok || source.displacementUvSets > 1u || source.displacementKey == 0u) return 0u;
		const uint32_t caseId = static_cast<uint32_t>(source.displacementKey);
		return caseId != 0u ? caseId : 1u;
	}

	uint32_t CoverageCase(const slab::mg::Program &program, const slab::mg::GeneratedProgram &source) {
		// Masked programs test it; blended ones give rays their opacity (D166, ClodHostRayTranslucency).
		if (!source.ok || program.alphaMode == slab::mg::AlphaMode::Opaque || program.coverage.cls != slab::mg::CoverageClass::Programmable) return 0u;
		const uint32_t caseId = static_cast<uint32_t>(source.key);
		return caseId != 0u ? caseId : 1u;
	}

	ProgramSourceStore::ProgramSourceStore(std::filesystem::path generatedRoot, std::filesystem::path archiveRoot, LogSink log)
		: m_generated(std::move(generatedRoot)), m_archive(std::move(archiveRoot)), m_log(std::move(log)) {}

	ProgramSourceStore::Written ProgramSourceStore::Ensure(const slab::mg::GeneratedProgram &source) {
		Written result;
		const MaterialProgramSources::Result written = m_generated.Ensure(source);
		if (!written.ok) {
			result.error = written.error;
			return result;
		}
		result.ok = true;
		result.includePath = written.includePath;
		AddResources(source.resources);
		// The archive only lets a later offline compile warm the program; the binding does not depend on it.
		if (const auto archived = m_archive.Ensure(source); !archived.ok) result.archiveError = archived.error;
		return result;
	}

	bool ProgramSourceStore::Retired(const std::filesystem::path &file) {
		std::string text;
		if (!ReadFileBytes(file, text)) return false;
		if (const auto version = slab::mg::ProgramSourceGeneratorVersion(text)) return *version != slab::mg::kHlslGeneratorVersion;
		// A dispatch (d_, c_, r_): it includes the programs it is over, each from the same folder.
		const std::string_view include = "#include \"";
		const std::string_view programs = slab::mg::kProgramsIncludePrefix;
		for (size_t at = text.find(include); at != std::string::npos; at = text.find(include, at + include.size())) {
			const size_t start = at + include.size();
			const size_t end = text.find('"', start);
			if (end == std::string::npos) break;
			const std::string_view path = std::string_view(text).substr(start, end - start);
			if (!path.starts_with(programs) || !path.substr(programs.size()).starts_with("p_")) continue;
			std::string program;
			const std::filesystem::path included = file.parent_path() / std::string(path.substr(programs.size()));
			if (!ReadFileBytes(included, program)) continue;
			if (const auto version = slab::mg::ProgramSourceGeneratorVersion(program); version && *version != slab::mg::kHlslGeneratorVersion) return true;
		}
		return false;
	}

	size_t ProgramSourceStore::RestoreArchived() {
		const std::filesystem::path from = m_archive.Directory();
		const std::filesystem::path to = m_generated.Directory();
		std::error_code ec;
		if (!std::filesystem::is_directory(from, ec) || std::filesystem::equivalent(from, to, ec)) return 0;
		std::filesystem::create_directories(to, ec);
		size_t copied = 0, differing = 0;
		for (std::filesystem::directory_iterator it(from, ec), end; !ec && it != end; it.increment(ec)) {
			const std::filesystem::path &file = it->path();
			const std::wstring name = file.filename().wstring();
			// Program files, displacement and coverage dispatches, and resource slot files.
			if (!it->is_regular_file() || !(name.starts_with(L"p_") || name.starts_with(L"d_") || name.starts_with(L"c_") || name.starts_with(L"r_")) ||
				file.extension() != L".hlsli")
				continue;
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
			Log(LogLevel::Info, std::format("Material programs: restored {} generated program files from {} to {}{}", copied, from.string(), to.string(),
											differing != 0u ? std::format(" ({} present with other bytes, left alone)", differing) : std::string{}));
		}
		return copied;
	}

	std::shared_ptr<const ProgramDispatch> ProgramSourceStore::MakeDispatchLocked(Kind kind, const std::map<uint32_t, Case> &cases, std::string &error) {
		const bool coverage = kind == Kind::Coverage;
		std::string includes, switchCases;
		for (const auto &[caseId, entry] : cases) {
			includes += std::format("#include \"{}\"\n", entry.includePath);
			if (coverage) {
				switchCases += std::format("    case 0x{:08x}u:\n        coverage = {}::EvaluateCoverage(s, row);\n        covered = coverage >= {}::EvaluateAlphaCutoff(s, row);\n        return true;\n",
										   caseId, entry.ns, entry.ns);
			} else {
				switchCases += std::format("    case 0x{:08x}u:\n        displacement = MaterialsDisplacementAlongNormal({}::EvaluateDisplacement(s, row), {}::kDisplacementComponents);\n        return true;\n",
										   caseId, entry.ns, entry.ns);
			}
		}
		const std::string body = coverage
									 ? includes + "\n// Whether the case's program covers s (its coverage against its cutoff), and the coverage; false: no such case.\n"
												  "bool MaterialsCoverageDispatch(uint caseId, MaterialsHostSample s, MaterialsInstanceRow row, out bool covered, out float coverage)\n"
												  "{\n    covered = true;\n    coverage = 1.0f;\n    switch (caseId)\n    {\n" +
										   switchCases + "    default:\n        return false;\n    }\n}\n"
									 : includes + "\n// The program value of the case's program at s (MaterialsHostSample, a point); false: no such case.\n"
												  "bool MaterialsDisplacementDispatch(uint caseId, MaterialsHostSample s, MaterialsInstanceRow row, out float4 displacement)\n"
												  "{\n    displacement = 0.0f.xxxx;\n    switch (caseId)\n    {\n" +
										   switchCases + "    default:\n        return false;\n    }\n}\n";
		auto dispatch = WriteDispatchFileLocked(coverage ? "c" : "d", coverage ? "MATERIALS_COVERAGE_DISPATCH" : "MATERIALS_DISPLACEMENT_DISPATCH",
												coverage ? "coverage" : "displacement", cases.size(), body, error);
		if (!dispatch) return nullptr;
		for (const auto &[caseId, entry] : cases) dispatch->cases.push_back(caseId);
		return dispatch;
	}

	std::shared_ptr<ProgramDispatch> ProgramSourceStore::WriteDispatchFileLocked(const char *prefix, const char *guard, const char *what, size_t count,
																				  const std::string &body, std::string &error) {
		uint64_t id = 0xcbf29ce484222325ull;
		for (const unsigned char c : body) {
			id ^= c;
			id *= 0x100000001b3ull;
		}
		if (id == 0u) id = 1u;
		auto dispatch = std::make_shared<ProgramDispatch>();
		dispatch->id = id;
		const std::string fileName = std::format("{}_{:016x}.hlsli", prefix, id);
		dispatch->includePath = std::string(kProgramsShaderPrefix) + fileName;
		dispatch->defineValue = L"\"" + std::wstring(dispatch->includePath.begin(), dispatch->includePath.end()) + L"\"";
		const std::string text = std::format("// Generated by the materials module's program sources (Materials/ProgramSourceStore.h): the {} "
											 "dispatch over {} {}.\n// Named by its content; never rewritten.\n#ifndef {}_{:016x}\n"
											 "#define {}_{:016x}\n\n{}\n#endif\n",
											 what, count, std::string_view(prefix) == "o" ? "sources" : "programs", guard, id, guard, id, body);
		if (!WriteFileAtomically(m_generated.Directory() / fileName, text, error) || !WriteFileAtomically(m_archive.Directory() / fileName, text, error)) {
			return nullptr;
		}
		return dispatch;
	}

	std::shared_ptr<const ProgramDispatch> ProgramSourceStore::WriteOverlayDispatch(const std::string &body, size_t sources, std::string &error) {
		std::scoped_lock lock(m_mutex);
		return WriteDispatchFileLocked("o", "MATERIALS_OVERLAY_DISPATCH", "overlay", sources, body, error);
	}

	// --- Provider resource sets (OP8.2) --------------------------------------------------------------------------------------

	uint64_t ProgramSourceStore::ResourceSet::Covering(std::span<const std::string> wanted) const {
		uint64_t revision = 0;
		for (const std::string &name : wanted) {
			const auto found = joined.find(name);
			if (found == joined.end()) return 0u;
			revision = (std::max)(revision, found->second);
		}
		return revision;
	}

	void ProgramSourceStore::SeedResourcesLocked() {
		if (m_resourcesSeeded) return;
		m_resourcesSeeded = true;
		std::vector<std::string> names;
		if (const ProgramSetArchive *archive = AcceptedArchiveLocked()) {
			for (const std::string &name : archive->resources) {
				if (!m_resourceFilter || m_resourceFilter(name)) names.push_back(name);
			}
		}
		if (!names.empty()) {
			AddResourcesLocked(names);
			Log(LogLevel::Info, std::format("Material programs: {} provider resource set(s) from the preprocess", names.size()));
		}
	}

	uint64_t ProgramSourceStore::AddResourcesLocked(std::span<const std::string> names) {
		std::vector<std::string> added;
		for (const std::string &name : names) {
			if (!name.empty() && !m_resources->joined.contains(name) && std::find(added.begin(), added.end(), name) == added.end()) added.push_back(name);
		}
		if (!added.empty()) {
			auto next = std::make_shared<ResourceSet>(*m_resources);
			++next->revision;
			for (std::string &name : added) {
				next->joined.emplace(name, next->revision);
				next->names.push_back(std::move(name));
			}
			std::sort(next->names.begin(), next->names.end());
			m_resources = std::move(next);
		}
		return m_resources->Covering(names);
	}

	std::shared_ptr<const ProgramSourceStore::ResourceSet> ProgramSourceStore::Resources() {
		std::scoped_lock lock(m_mutex);
		SeedResourcesLocked();
		return m_resources;
	}

	uint64_t ProgramSourceStore::AddResources(std::span<const std::string> names) {
		std::scoped_lock lock(m_mutex);
		SeedResourcesLocked();
		const uint64_t before = m_resources->revision;
		const uint64_t covering = AddResourcesLocked(names);
		if (m_resources->revision != before) {
			std::string list;
			for (const std::string &name : m_resources->names) list += (list.empty() ? "" : ", ") + name;
			Log(LogLevel::Info, std::format("Material programs: provider resource sets now {} (revision {})", list, m_resources->revision));
		}
		return covering;
	}

	bool ProgramSourceStore::WriteResourceSet(std::span<const slab::mg::GeneratedProgram> sources, std::string &error) {
		std::vector<std::string> names;
		for (const auto &source : sources) names.insert(names.end(), source.resources.begin(), source.resources.end());
		std::sort(names.begin(), names.end());
		names.erase(std::unique(names.begin(), names.end()), names.end());
		std::scoped_lock lock(m_mutex);
		return UpdateArchiveLocked([&](ProgramSetArchive &archive) { archive.resources = names; }, error);
	}

	std::shared_ptr<const ProgramDispatch> ProgramSourceStore::WriteResourceSlots(const std::string &body, size_t names, std::string &error) {
		std::scoped_lock lock(m_mutex);
		return WriteDispatchFileLocked("r", "MATERIALS_RESOURCE_SLOTS", "resource slot", names, body, error);
	}

	void ProgramSourceStore::RetargetLocked(Kind kind) {
		Set &set = SetOf(kind);
		const char *what = kind == Kind::Coverage ? "coverage" : "displacement";
		// A coverage dispatch over no case would only cost its passes a variant.
		if (kind == Kind::Coverage && set.cases.empty()) {
			set.target = nullptr;
			return;
		}
		std::string error;
		auto dispatch = MakeDispatchLocked(kind, set.cases, error);
		if (!dispatch) {
			Log(LogLevel::Error, std::format("Material programs: cannot write the {} dispatch over {} programs ({}); the passes keep {:016x}", what,
											 set.cases.size(), error, set.target ? set.target->id : 0u));
			return;
		}
		{
			// A case's program read its resource sets before its case was added (Ensure adds them): the set now covers them all.
			SeedResourcesLocked();
			auto stamped = std::make_shared<ProgramDispatch>(*dispatch);
			stamped->resourceRevision = m_resources->revision;
			dispatch = std::move(stamped);
		}
		set.made[dispatch->id] = dispatch;
		if (!set.target || set.target->id != dispatch->id) {
			Log(LogLevel::Info, std::format("Material programs: {} dispatch {:016x} over {} programs", what, dispatch->id, dispatch->cases.size()));
		}
		set.target = std::move(dispatch);
	}

	void ProgramSourceStore::SeedLocked(Kind kind) {
		Set &set = SetOf(kind);
		if (set.seeded) return;
		set.seeded = true;
		const ProgramSetArchive *archive = AcceptedArchiveLocked();
		std::istringstream in(archive ? (kind == Kind::Coverage ? archive->coverageSet : archive->displacementSet) : std::string());
		size_t missing = 0;
		for (std::string line; std::getline(in, line);) {
			std::istringstream fields(line);
			std::string caseText, includePath, ns, keyText;
			if (!(fields >> caseText >> includePath >> ns)) continue;
			// A displacement case names its slice's key (OP6.4); a line without one is from before cases were slices: left out.
			uint64_t key = 0;
			if (kind == Kind::Displacement) {
				if (!(fields >> keyText)) continue;
				key = std::strtoull(keyText.c_str(), nullptr, 16);
			}
			const uint32_t caseId = static_cast<uint32_t>(std::strtoul(caseText.c_str(), nullptr, 16));
			const std::string fileName = includePath.substr(includePath.find_last_of('/') + 1u);
			const std::filesystem::path local = m_generated.Directory() / fileName;
			std::error_code ec;
			if (!std::filesystem::exists(local, ec)) {
				std::string bytes, error;
				if (!ReadFileBytes(m_archive.Directory() / fileName, bytes) || !WriteFileAtomically(local, bytes, error)) {
					++missing;
					continue;
				}
			}
			if (caseId != 0u) set.cases.emplace(caseId, Case{includePath, ns, key});
		}
		if (missing != 0u) {
			Log(LogLevel::Warn, std::format("Material programs: {} programs of the preprocess's {} set have no file; left out", missing,
											kind == Kind::Coverage ? "coverage" : "displacement"));
		}
		RetargetLocked(kind);
	}

	bool ProgramSourceStore::AddCaseLocked(Kind kind, uint32_t caseId, uint64_t key, const std::string &includePath, const std::string &ns,
										   std::string *holder) {
		SeedLocked(kind);
		Set &set = SetOf(kind);
		const auto [it, inserted] = set.cases.emplace(caseId, Case{includePath, ns, key});
		if (inserted) {
			RetargetLocked(kind);
			return true;
		}
		// The same program, or (displacement) another program whose slice has the same text: it shares the case (OP6.4).
		if (it->second.includePath == includePath || (key != 0u && it->second.key == key)) return true;
		if (holder) *holder = it->second.includePath;
		return false;
	}

	bool ProgramSourceStore::AddDisplacementCase(uint32_t caseId, uint64_t key, const std::string &includePath, const std::string &ns, std::string *holder) {
		std::scoped_lock lock(m_mutex);
		return AddCaseLocked(Kind::Displacement, caseId, key, includePath, ns, holder);
	}

	bool ProgramSourceStore::AddCoverageCase(uint32_t caseId, const std::string &includePath, const std::string &ns, std::string *holder) {
		std::scoped_lock lock(m_mutex);
		return AddCaseLocked(Kind::Coverage, caseId, 0u, includePath, ns, holder);
	}

	std::shared_ptr<const ProgramDispatch> ProgramSourceStore::DisplacementTarget() {
		std::scoped_lock lock(m_mutex);
		SeedLocked(Kind::Displacement);
		return m_displacement.target;
	}

	std::shared_ptr<const ProgramDispatch> ProgramSourceStore::CoverageTarget() {
		std::scoped_lock lock(m_mutex);
		SeedLocked(Kind::Coverage);
		return m_coverage.target;
	}

	std::shared_ptr<const ProgramDispatch> ProgramSourceStore::DisplacementDispatchById(uint64_t id) const {
		std::scoped_lock lock(m_mutex);
		const auto found = m_displacement.made.find(id);
		return found == m_displacement.made.end() ? nullptr : found->second;
	}

	std::shared_ptr<const ProgramDispatch> ProgramSourceStore::CoverageDispatchById(uint64_t id) const {
		std::scoped_lock lock(m_mutex);
		const auto found = m_coverage.made.find(id);
		return found == m_coverage.made.end() ? nullptr : found->second;
	}

	std::shared_ptr<const ProgramDispatch> ProgramSourceStore::WriteSetLocked(Kind kind, std::span<const slab::mg::GeneratedProgram> sources, std::string &error) {
		const bool coverage = kind == Kind::Coverage;
		std::map<uint32_t, Case> cases;
		std::string set;
		for (const auto &source : sources) {
			// Coverage cases come from the caller, which knows their programs; numbered as CoverageCase numbers them.
			const uint32_t caseId = coverage ? (source.ok ? (static_cast<uint32_t>(source.key) != 0u ? static_cast<uint32_t>(source.key) : 1u) : 0u)
											 : DisplacementCase(source);
			if (caseId == 0u) continue;
			const uint64_t key = coverage ? 0u : source.displacementKey;
			if (const auto [it, inserted] = cases.emplace(caseId, Case{source.includePath, source.ns, key}); !inserted) {
				// A program sharing another's displacement slice (OP6.4) is served by that program's case.
				if (it->second.includePath != source.includePath && (key == 0u || it->second.key != key)) {
					Log(LogLevel::Warn, std::format("Material programs: {} case {:08x} of {} is also {}'s; left out", coverage ? "coverage" : "displacement", caseId,
													source.fileName, it->second.includePath));
				}
				continue;
			}
			set += coverage ? std::format("{:08x} {} {}\n", caseId, source.includePath, source.ns)
							: std::format("{:08x} {} {} {:016x}\n", caseId, source.includePath, source.ns, key);
		}
		std::shared_ptr<const ProgramDispatch> dispatch;
		if (!coverage || !cases.empty()) {
			dispatch = MakeDispatchLocked(kind, cases, error);
			if (!dispatch) return nullptr;
		}
		if (!UpdateArchiveLocked([&](ProgramSetArchive &archive) { (coverage ? archive.coverageSet : archive.displacementSet) = set; }, error)) return nullptr;
		return dispatch;
	}

	std::shared_ptr<const ProgramDispatch> ProgramSourceStore::WriteDisplacementSet(std::span<const slab::mg::GeneratedProgram> sources, std::string &error) {
		std::scoped_lock lock(m_mutex);
		return WriteSetLocked(Kind::Displacement, sources, error);
	}

	std::shared_ptr<const ProgramDispatch> ProgramSourceStore::WriteCoverageSet(std::span<const slab::mg::GeneratedProgram> cases, std::string &error) {
		std::scoped_lock lock(m_mutex);
		return WriteSetLocked(Kind::Coverage, cases, error);
	}

	// --- The program-set archive (OP9.7) ----------------------------------------------------------------------------------------

	const ProgramSetArchive *ProgramSourceStore::AcceptedArchiveLocked() {
		if (!m_archiveLoaded) {
			m_archiveLoaded = true;
			ProgramSetRead read = ReadProgramSetArchive(ArchiveFile(), CurrentProgramSetIdentity());
			if (read.Accepted()) {
				m_accepted = std::move(read.archive);
			} else if (!read.rejected.empty()) {
				Log(LogLevel::Warn, std::format("Material programs: the program-set archive {} is not this build's ({}); its sets are not used, and the "
												"next preprocess rebuilds it",
												ArchiveFile().string(), read.rejected));
			}
		}
		return m_accepted ? &*m_accepted : nullptr;
	}

	bool ProgramSourceStore::Archived(uint64_t program) {
		std::scoped_lock lock(m_mutex);
		if (!m_archivedPrograms) {
			m_archivedPrograms.emplace();
			if (const ProgramSetArchive *archive = AcceptedArchiveLocked()) {
				for (const ProgramSetEntry &entry : archive->programs) m_archivedPrograms->insert(entry.identity);
			}
		}
		return m_archivedPrograms->contains(program);
	}

	bool ProgramSourceStore::UpdateArchiveLocked(const std::function<void(ProgramSetArchive &)> &edit, std::string &error) {
		const ProgramSetIdentity current = CurrentProgramSetIdentity();
		ProgramSetRead read = ReadProgramSetArchive(ArchiveFile(), current);
		ProgramSetArchive archive;
		if (read.Accepted()) {
			archive = std::move(*read.archive);
		} else {
			archive.identity = current;
			// Another compiled side's sources stay until the offline compile replaces the entries (they are graphs, still readable).
			if (read.archive) {
				archive.generation = read.archive->generation;
				archive.programs = std::move(read.archive->programs);
			}
		}
		edit(archive);
		if (!WriteProgramSetArchive(ArchiveFile(), archive, error)) return false;
		std::error_code ec;
		for (const char *retired : kRetiredSetFiles) std::filesystem::remove(m_archive.Directory() / retired, ec);
		return true;
	}

	ProgramSetRead ProgramSourceStore::ReadArchive() const {
		std::scoped_lock lock(m_mutex);
		return ReadProgramSetArchive(ArchiveFile(), CurrentProgramSetIdentity());
	}

	bool ProgramSourceStore::WriteProgramEntries(std::vector<ProgramSetEntry> programs, uint32_t generation, std::vector<std::string> providers,
												 std::string &error) {
		std::scoped_lock lock(m_mutex);
		return UpdateArchiveLocked(
			[&](ProgramSetArchive &archive) {
				archive.programs = std::move(programs);
				archive.generation = generation;
				archive.providers = std::move(providers);
			},
			error);
	}

	ProgramSetEntry ProgramSourceStore::MakeUsage(const slab::mg::Program &program, const slab::mg::GeneratedProgram &source,
												   const slab::mg::MaterialGraph &graph, std::string name, std::string options, bool hostDebug) {
		ProgramSetEntry usage;
		usage.identity = program.hash.value;
		usage.fileName = source.fileName;
		usage.ns = source.ns;
		usage.name = std::move(name);
		usage.options = std::move(options);
		usage.hostDebug = hostDebug;
		usage.source = slab::mg::SerializeMaterialGraph(graph);
		SetProgramSetLink(usage, program);
		return usage;
	}

	void ProgramSourceStore::RecordUsage(const ProgramSetEntry &entry) {
		const std::filesystem::path file = m_archive.Directory() / kProgramUsageDirectory / std::format("u_{:016x}.bin", entry.identity);
		std::scoped_lock lock(m_mutex);
		std::error_code ec;
		if (std::filesystem::exists(file, ec)) return;
		std::string error;
		if (!WriteFileAtomically(file, SerializeProgramUsage(entry, CurrentProgramSetIdentity()), error)) {
			Log(LogLevel::Warn, std::format("Material programs: cannot record {} as known usage ({}); a preprocess will not compile it", entry.fileName, error));
		}
	}

	std::vector<ProgramSetEntry> ProgramSourceStore::TakeUsage(size_t *unreadable) {
		std::vector<ProgramSetEntry> entries;
		size_t bad = 0;
		const std::filesystem::path directory = m_archive.Directory() / kProgramUsageDirectory;
		std::scoped_lock lock(m_mutex);
		std::error_code ec;
		std::vector<std::filesystem::path> files;
		for (std::filesystem::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
			if (it->is_regular_file() && it->path().extension() == L".bin") files.push_back(it->path());
		}
		std::sort(files.begin(), files.end());
		for (const std::filesystem::path &file : files) {
			std::string bytes, error;
			ProgramSetIdentity identity;
			std::optional<ProgramSetEntry> entry;
			if (ReadFileBytes(file, bytes)) entry = DeserializeProgramUsage(bytes, identity, error);
			if (entry) {
				entries.push_back(std::move(*entry));
			} else {
				++bad;
			}
			std::filesystem::remove(file, ec);
		}
		if (unreadable) *unreadable = bad;
		return entries;
	}

} // namespace materials
