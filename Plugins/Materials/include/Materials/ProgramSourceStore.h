#pragma once
// A host's generated program files (Materials_Overhaul_Plan.md §11.1, OP6b.2c): the programs it binds, their archive, and the
// displacement dispatch over the displacing ones.
//
//   - Programs: each bound program's file (MaterialProgramSources) under the host's generated root, and a copy in the archive root,
//     which a host keeps beside its compile manifest so that an offline compile from another folder finds the file at the same
//     logical path (RestoreArchived copies the archive back).
//   - Displacement cases: a program with a displacement output (one that reads its height through one UV set:
//     GeneratedProgram::displacementUvSet) is a case, numbered by the low 32 bits of its file's content key (DisplacementCase).
//     The dispatch is a generated file, MaterialsPrograms/d_<id>.hlsli (id a hash of its text), with one function over every
//     case the store holds:
//         bool MaterialsDisplacementDispatch(uint caseId, MaterialsHostSample s, MaterialsInstanceRow row, out float4 displacement)
//     The set only grows. It starts from the set the last offline compile wrote (WriteDisplacementSet, read on first use), so a
//     warm launch starts with the dispatch that compile built. Which passes compile the dispatch, and when they switch to a new
//     one, is the host's.
//
// Thread-safe. CPU-only and free of renderer types.

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "Materials/MaterialProgramSources.h"
#include "Materials/ModuleLog.h"
#include "SlabCore/MaterialHlsl.h"

namespace materials {

	// A displacement dispatch: a generated file over a set of displacement cases.
	struct DisplacementDispatch {
		uint64_t id = 0;             // a hash of the file's text, never 0
		std::string includePath;     // "MaterialsPrograms/d_<id>.hlsli"
		std::vector<uint32_t> cases; // sorted
		std::wstring defineValue;    // the quoted include path, for a host's define
	};

	// Whether a generated program is a displacement case, and its case (0: not one).
	uint32_t DisplacementCase(const slab::mg::GeneratedProgram &source);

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

		// Adds a displacement case and, when it is new, makes the dispatch over the set the target. False when another program
		// already holds the case (`holder`: its include path); the program then has no case.
		bool AddDisplacementCase(uint32_t caseId, const std::string &includePath, const std::string &ns, std::string *holder = nullptr);
		// The dispatch over every case (first use: the last offline compile's set). Null when none could be written.
		std::shared_ptr<const DisplacementDispatch> DisplacementTarget();
		// A dispatch this store made, by id (null: not one of its own).
		std::shared_ptr<const DisplacementDispatch> DisplacementDispatchById(uint64_t id) const;
		// The offline compile: the dispatch over the cases among `sources` (their files already written), and that set written
		// to the archive as the one a runtime starts with. Null with `error` set when a file cannot be written.
		std::shared_ptr<const DisplacementDispatch> WriteDisplacementSet(std::span<const slab::mg::GeneratedProgram> sources, std::string &error);

		const std::filesystem::path &GeneratedRoot() const { return m_generated.Root(); }
		std::filesystem::path GeneratedDirectory() const { return m_generated.Directory(); }
		std::filesystem::path ArchiveDirectory() const { return m_archive.Directory(); }

	  private:
		struct Case {
			std::string includePath;
			std::string ns;
		};
		std::shared_ptr<const DisplacementDispatch> MakeDispatchLocked(const std::map<uint32_t, Case> &cases, std::string &error);
		void RetargetLocked();
		void SeedLocked();
		void Log(LogLevel level, const std::string &message) const {
			if (m_log) m_log(level, message);
		}

		MaterialProgramSources m_generated;
		MaterialProgramSources m_archive;
		LogSink m_log;
		mutable std::mutex m_mutex;
		bool m_seeded = false;
		std::map<uint32_t, Case> m_cases;
		std::shared_ptr<const DisplacementDispatch> m_target;
		std::unordered_map<uint64_t, std::shared_ptr<const DisplacementDispatch>> m_made;
	};

} // namespace materials
