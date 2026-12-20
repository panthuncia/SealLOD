#pragma once
// A host's generated program files (Materials_Overhaul_Plan.md §11.1, OP6b.2c): the programs it binds, their archive, and the
// dispatches over the displacing ones and the programmable coverages.
//
//   - Programs: each bound program's file (MaterialProgramSources) under the host's generated root, and a copy in the archive root,
//     which a host keeps beside its compile manifest so that an offline compile from another folder finds the file at the same
//     logical path (RestoreArchived copies the archive back).
//   - Displacement cases: a program with a displacement output a host can evaluate at a point (one that reads at most
//     one UV set: GeneratedProgram::displacementUvSets) is a case, numbered by the low 32 bits of its displacement slice's key
//     (GeneratedProgram::displacementKey, a hash of EvaluateDisplacement's text; DisplacementCase). Programs with equal slices
//     share one case (OP6.4): the dispatch calls the first one's EvaluateDisplacement, whose text is theirs too.
//     The dispatch is a generated file, MaterialsPrograms/d_<id>.hlsli (id a hash of its text), with one function over every
//     case the store holds:
//         bool MaterialsDisplacementDispatch(uint caseId, MaterialsHostSample s, MaterialsInstanceRow row, out float4 displacement)
//     The set only grows. It starts from the set the last offline compile wrote (WriteDisplacementSet, read on first use from the
//     program-set archive), so a warm launch starts with the dispatch that compile built. Which passes compile the dispatch, and
//     when they switch to a new one, is the host's.
//   - Coverage cases (OP6.3c): a program whose coverage is programmable (class 3) in mask or blend mode (D166) is a case, numbered the same way
//     (CoverageCase). Its dispatch, MaterialsPrograms/c_<id>.hlsli, has the same rules and one function over every case:
//         bool MaterialsCoverageDispatch(uint caseId, MaterialsHostSample s, MaterialsInstanceRow row, out bool covered, out float coverage)
//     for passes that test coverage where no program of their own can run (inline ray queries; Materials_Overhaul_Plan.md §16
//     item 6). Unlike the displacement dispatch there is none over no case (CoverageTarget is null).
//   - The overlay dispatch (OP7.1, Materials/OverlaySources.h): MaterialsPrograms/o_<id>.hlsli over a host's overlay sources,
//     written once from the source set's text (WriteOverlayDispatch).
//   - Provider resource sets (OP8.2, Materials/ProviderLibrary.h): the resource sets the bound programs' providers read
//     (GeneratedProgram::resources), whose union a host declares on the passes that run programs (Resources). The set only grows
//     and starts from the one the last offline compile wrote (WriteResourceSet). WriteResourceSlots writes a host's file naming
//     a set's resources, MaterialsPrograms/r_<id>.hlsli, for a shader library whose slot list must hold them.
//   - The program-set archive (OP9.7, Materials/ProgramSetArchive.h): the offline compile's programs and the three sets above,
//     MaterialsPrograms/program_set.bin in the archive root. The sets are seeded only from an archive whose compiled side
//     (generator, compiler, kinds) is this process's; another is rejected with a warning and rebuilt by the next offline compile.
//     A runtime records the programs it registers as known usage (RecordUsage), which the offline compile takes (TakeUsage).
//
// Thread-safe. CPU-only and free of renderer types.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "Materials/MaterialProgramSources.h"
#include "Materials/ModuleLog.h"
#include "Materials/ProgramSetArchive.h"
#include "SlabCore/MaterialHlsl.h"
#include "SlabCore/MaterialProgram.h"

namespace materials {

	// A dispatch: a generated file over a set of cases (displacement or coverage).
	struct ProgramDispatch {
		uint64_t id = 0;             // a hash of the file's text, never 0
		std::string includePath;     // "MaterialsPrograms/d_<id>.hlsli"
		std::vector<uint32_t> cases; // sorted
		std::wstring defineValue;    // the quoted include path, for a host's define
		// The provider resource set's revision (ResourceSet::revision) when it was made: its cases read no set that joined later,
		// so a host runs it on passes declared at that revision or later (OP8.2).
		uint64_t resourceRevision = 0;
	};

	// Whether a generated program is a displacement case, and its case (0: not one).
	uint32_t DisplacementCase(const slab::mg::GeneratedProgram &source);
	// Whether a program is a coverage case, and its case (0: not one): a mask whose coverage is programmable.
	uint32_t CoverageCase(const slab::mg::Program &program, const slab::mg::GeneratedProgram &source);

	class ProgramSourceStore {
	  public:
		// generatedRoot: the include root the host registers (files go to generatedRoot/MaterialsPrograms); archiveRoot: the
		// archive's root (archiveRoot/MaterialsPrograms).
		ProgramSourceStore(std::filesystem::path generatedRoot, std::filesystem::path archiveRoot, LogSink log = {});

		struct Written {
			bool ok = false;
			std::string includePath; // "MaterialsPrograms/p_<key>.hlsli"
			std::string error;		 // !ok: the program's file could not be written
			std::string archiveError; // the archive copy could not be written (the file itself was)
		};
		// Writes the program's file (once) and its archive copy.
		Written Ensure(const slab::mg::GeneratedProgram &source);
		// Copies archived program and dispatch files missing from the generated folder; returns the files copied.
		size_t RestoreArchived();
		// Whether this build can no longer make a generated file (a file of the generated folder or the archive): a program file
		// another generator version wrote (its name hashes the version, so this build never names it), or a dispatch that includes
		// one. No launch of this build includes such a file, so a recorded pipeline that names one is never requested again: the
		// compile manifest's replay skips it. False for a file it cannot read.
		static bool Retired(const std::filesystem::path &file);

		// Adds a displacement case (`key`: the slice's displacementKey) and, when it is new, makes the dispatch over the set the
		// target. A program whose slice has the same key shares the case. False when a program with another slice already holds
		// the case number (`holder`: its include path); the program then has no case.
		bool AddDisplacementCase(uint32_t caseId, uint64_t key, const std::string &includePath, const std::string &ns, std::string *holder = nullptr);
		// The dispatch over every case (first use: the last offline compile's set). Null when none could be written.
		std::shared_ptr<const ProgramDispatch> DisplacementTarget();
		// A dispatch this store made, by id (null: not one of its own).
		std::shared_ptr<const ProgramDispatch> DisplacementDispatchById(uint64_t id) const;
		// The offline compile: the dispatch over the cases among `sources` (their files already written), and that set written
		// to the archive as the one a runtime starts with. Null with `error` set when a file cannot be written.
		std::shared_ptr<const ProgramDispatch> WriteDisplacementSet(std::span<const slab::mg::GeneratedProgram> sources, std::string &error);

		// The same for coverage cases. CoverageTarget is null while the store holds no case; WriteCoverageSet takes the cases'
		// sources only (the caller knows their programs: CoverageCase) and returns null without error for none.
		bool AddCoverageCase(uint32_t caseId, const std::string &includePath, const std::string &ns, std::string *holder = nullptr);
		std::shared_ptr<const ProgramDispatch> CoverageTarget();
		std::shared_ptr<const ProgramDispatch> CoverageDispatchById(uint64_t id) const;
		std::shared_ptr<const ProgramDispatch> WriteCoverageSet(std::span<const slab::mg::GeneratedProgram> cases, std::string &error);

		// The overlay dispatch (OP7.1): `body` is OverlaySourceSet::DispatchText over `sources` sources, written once as
		// MaterialsPrograms/o_<id>.hlsli (and its archive copy). Null with `error` set when it cannot be written.
		std::shared_ptr<const ProgramDispatch> WriteOverlayDispatch(const std::string &body, size_t sources, std::string &error);

		// Provider resource sets (OP8.2; Materials/ProviderLibrary.h): the union of GeneratedProgram::resources over every program
		// the store wrote (Ensure), which a host declares on the passes that run programs. It only grows; it starts from the set
		// the last offline compile wrote (WriteResourceSet), so a warm launch declares what that compile's programs read.
		struct ResourceSet {
			uint64_t revision = 0;          // increments when a name joins; 1 after a non-empty seed
			std::vector<std::string> names; // sorted
			std::map<std::string, uint64_t, std::less<>> joined; // the revision each name joined at
			// The revision covering `names` (the latest at which one of them joined); 0 for none, or a name not in the set.
			uint64_t Covering(std::span<const std::string> names) const;
		};
		std::shared_ptr<const ResourceSet> Resources();
		// Adds resource set names (Ensure adds each program's); returns the revision that covers them.
		uint64_t AddResources(std::span<const std::string> names);
		// The offline compile: the union over `sources`, written to the archive as the set a runtime starts with.
		bool WriteResourceSet(std::span<const slab::mg::GeneratedProgram> sources, std::string &error);
		// A host's generated file over a resource set (`body`: HLSL naming its resources, for a library whose slot scan must list
		// them): MaterialsPrograms/r_<id>.hlsli, written once, and its archive copy. Null with `error` set when it cannot be written.
		std::shared_ptr<const ProgramDispatch> WriteResourceSlots(const std::string &body, size_t names, std::string &error);

		// --- The program-set archive (OP9.7) ---
		// The archive as written, whatever its compiled side (an offline compile reuses its sources; `rejected` says why a runtime
		// would not seed from it).
		ProgramSetRead ReadArchive() const;
		// The offline compile: the archive's programs, its generation and the provider registrations, beside the sets the Write*Set
		// calls wrote (an archive of another compiled side is replaced by one of this process's).
		bool WriteProgramEntries(std::vector<ProgramSetEntry> programs, uint32_t generation, std::vector<std::string> providers, std::string &error);
		// Whether the archive this process may seed from holds the program: the offline compile built it and its variants, so a
		// bind of it compiles nothing (a host's bind policy, D182). False without an accepted archive.
		bool Archived(uint64_t program);
		// A runtime's known usage: writes the entry as MaterialsPrograms/usage/u_<identity>.bin unless that file exists. The offline
		// compile deletes the files it takes, so each launch after one records what it registers again.
		void RecordUsage(const ProgramSetEntry &entry);
		// The usage entry of a program a host registers (ProgramRuntime::Register, RegisterContributorProgram): its identity,
		// generated file and namespace, the material graph it compiles from, the host's name for its compile options, whether it has
		// the host's evaluation debug dimensions, and its link.
		static ProgramSetEntry MakeUsage(const slab::mg::Program &program, const slab::mg::GeneratedProgram &source, const slab::mg::MaterialGraph &graph,
										 std::string name, std::string options, bool hostDebug);
		// Which of the archive's resource sets this process seeds (the host's: the sets its registered providers read). Set
		// before the first seed; none: every set.
		void SetResourceFilter(std::function<bool(std::string_view)> filter) {
			std::scoped_lock lock(m_mutex);
			m_resourceFilter = std::move(filter);
		}
		// The offline compile: every usage file's entry, the files deleted. `unreadable`: files of another format, deleted too.
		std::vector<ProgramSetEntry> TakeUsage(size_t *unreadable = nullptr);
		std::filesystem::path ArchiveFile() const { return m_archive.Directory() / kProgramSetArchiveFile; }

		const std::filesystem::path &GeneratedRoot() const { return m_generated.Root(); }
		std::filesystem::path GeneratedDirectory() const { return m_generated.Directory(); }
		std::filesystem::path ArchiveDirectory() const { return m_archive.Directory(); }

	  private:
		struct Case {
			std::string includePath;
			std::string ns;
			uint64_t key = 0; // a displacement case's slice key (0: a coverage case)
		};
		enum class Kind { Displacement, Coverage };
		// One kind's cases, its target and the dispatches made for it.
		struct Set {
			bool seeded = false;
			std::map<uint32_t, Case> cases;
			std::shared_ptr<const ProgramDispatch> target;
			std::unordered_map<uint64_t, std::shared_ptr<const ProgramDispatch>> made;
		};
		Set &SetOf(Kind kind) { return kind == Kind::Displacement ? m_displacement : m_coverage; }
		const Set &SetOf(Kind kind) const { return kind == Kind::Displacement ? m_displacement : m_coverage; }
		std::shared_ptr<const ProgramDispatch> MakeDispatchLocked(Kind kind, const std::map<uint32_t, Case> &cases, std::string &error);
		std::shared_ptr<ProgramDispatch> WriteDispatchFileLocked(const char *prefix, const char *guard, const char *what, size_t count, const std::string &body,
																 std::string &error);
		void RetargetLocked(Kind kind);
		void SeedLocked(Kind kind);
		bool AddCaseLocked(Kind kind, uint32_t caseId, uint64_t key, const std::string &includePath, const std::string &ns, std::string *holder);
		std::shared_ptr<const ProgramDispatch> WriteSetLocked(Kind kind, std::span<const slab::mg::GeneratedProgram> sources, std::string &error);
		void Log(LogLevel level, const std::string &message) const {
			if (m_log) m_log(level, message);
		}

		MaterialProgramSources m_generated;
		MaterialProgramSources m_archive;
		LogSink m_log;
		mutable std::mutex m_mutex;
		Set m_displacement;
		Set m_coverage;
		void SeedResourcesLocked();
		// The archive's sets as this process may seed from them (null: none, or rejected), read once.
		const ProgramSetArchive *AcceptedArchiveLocked();
		// Reads the archive (a fresh one of this process's compiled side when there is none or it is rejected), applies `edit`
		// and writes it; the pre-archive set files of the last build go.
		bool UpdateArchiveLocked(const std::function<void(ProgramSetArchive &)> &edit, std::string &error);
		bool m_archiveLoaded = false;
		std::optional<ProgramSetArchive> m_accepted;
		std::optional<std::unordered_set<uint64_t>> m_archivedPrograms; // the accepted archive's identities, made on first ask
		std::function<bool(std::string_view)> m_resourceFilter;
		uint64_t AddResourcesLocked(std::span<const std::string> names);
		bool m_resourcesSeeded = false;
		std::shared_ptr<const ResourceSet> m_resources = std::make_shared<const ResourceSet>();
	};

} // namespace materials
