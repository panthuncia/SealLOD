#pragma once
// The program runtime (Materials_Overhaul_Plan.md §11.1, OP6b.2; OD20): what depends only on programs and instances, with no
// material row, geometry representation or consumer pipeline in it. A host keeps those (BasicRenderer: BrMaterialProgramTable)
// and drives the runtime from its own thread; the runtime is not thread-safe.
//
//   - Programs, one entry per generated program, keyed by its file name (GeneratedProgram::fileName). An entry's index is the
//     program's slot (MaterialsInstanceRow::program) and is never reused: a retired program's key is forgotten, so binding it
//     again makes a new entry. A program with no instance for `retireIdleCommits` commits retires (Tick).
//   - Instances: rows of a MaterialInstancePool, reference counted by the host's handles (Retain, Release). The last release
//     frees the row after `instanceGraceCommits` commits (0: at once), so storage a frame still binds is not reused under it.
//   - Values: per-frame dynamic values per instance (the host maps its material rows to instances and sets them), and
//     per-instance values per object (its stable id) and slot, for every program with that slot.
//   - Storage: the CPU images of what the kernel's load hooks read (BuildStorage), for the host to upload or publish.
//
// CPU-only and free of renderer types.

#include <array>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "Materials/MaterialBindingSpans.h"
#include "Materials/MaterialInstanceData.h"
#include "SlabCore/MaterialHlsl.h"
#include "SlabCore/MaterialProgram.h"

namespace materials {

	inline constexpr uint32_t kNoProgram = UINT32_MAX;

	// A program as a host hands it over: the compiled program, the instance it was compiled with and its generated source.
	struct ProgramSource {
		std::string material; // the name it was bound under, for logs
		std::shared_ptr<const slab::mg::Program> program;
		slab::mg::Instance instance;
		slab::mg::GeneratedProgram source;
	};

	struct RuntimeProgram {
		ProgramSource source;
		std::string key;  // the generated file's name
		std::string name; // "<material> (<key>)"
		// The high preset's record in words (OD5: at most 96 bytes); 0 for a program whose every pixel is simple
		// (SurfaceShape::maySimple), which never writes one.
		uint32_t recordWords = 0;
		uint32_t closures = 0;                   // after the high preset's fit
		slab::mg::ConstantLayout dynamicLayout;  // the per-frame dynamic slots (material.*)
		slab::mg::ConstantLayout instanceLayout; // the per-instance slots (instance.*)
		slab::mg::FeedbackPlan feedback;         // footprint feedback per role (MaterialFeedback.h)
		uint32_t instances = 0;                  // instance rows of this program in use (not yet freed)
		uint32_t idleCommits = 0;                // commits in a row with no instance
		bool retired = false;
		bool InFamily() const { return source.program && source.program->family.valid; }
	};

	// What the kernel's load hooks read (materialProgram.hlsli and the host's MaterialsHostLoad* hooks), as 16-byte rows.
	struct ProgramStorage {
		using Row16 = std::array<uint32_t, 4>;
		std::vector<MaterialInstanceRow> rows;          // per instance
		std::vector<Row16> constants;                   // the constant pool
		std::vector<MaterialBindingSpanEntry> spans;    // per binding role of an instance
		std::vector<uint32_t> dynamicOffsets;           // per instance: the first row of its dynamic record in `dynamic`, or ~0
		std::vector<Row16> dynamic;                     // row 0 unused; then the dynamic and per-instance records
		std::vector<Row16> instanceRecords;             // the (object, program) table (MaterialDynamicRecord.h)
	};

	class ProgramRuntime {
	  public:
		using Values = std::map<std::string, std::array<float, 4>>;
		struct Config {
			uint32_t retireIdleCommits = 600;
			uint32_t instanceGraceCommits = 0;
		};
		ProgramRuntime() : ProgramRuntime(Config{}) {}
		explicit ProgramRuntime(Config config) : m_config(config) {}

		// Programs.
		uint32_t Find(std::string_view key) const;
		// A new entry for a program not found (the caller has checked Find). Its source must have compiled and been fitted.
		uint32_t Add(ProgramSource source);
		// Entries never move: a host may keep a pointer to one.
		const RuntimeProgram &Program(uint32_t program) const { return m_programs[program]; }
		uint32_t ProgramCount() const { return static_cast<uint32_t>(m_programs.size()); }
		// One commit: counts idle commits of programs with no instance (those in `keep` never idle), retires those idle for
		// retireIdleCommits and returns them, and frees instance rows whose grace has passed.
		std::vector<uint32_t> Tick(std::span<const uint32_t> keep = {});

		// Instances. AddInstance returns a row with no use: the host retains it for each handle it keeps.
		uint32_t AddInstance(uint32_t program, const slab::mg::Instance &instance, std::span<const std::string> streams,
							 const ResolveProgramTexture &resolve);
		// Repacks an instance row in place with a new instance of `program` (the row's program or one of the same layout).
		void ReplaceInstance(uint32_t row, uint32_t program, const slab::mg::Instance &instance, std::span<const std::string> streams,
							 const ResolveProgramTexture &resolve);
		void Retain(uint32_t row);
		// The last release frees the row (after the grace).
		void Release(uint32_t row);
		uint32_t ProgramOf(uint32_t row) const { return m_instances.Rows()[row].program; }
		// The row's handles (0: free, or freed after its grace).
		uint32_t Uses(uint32_t row) const { return row < m_uses.size() ? m_uses[row] : 0u; }
		bool IsInstance(uint32_t row) const { return row < m_instances.Rows().size(); }
		const MaterialInstancePool &Instances() const { return m_instances; }

		// Values. Dynamic values are replaced as a whole set: per instance, the material values the host's rows give it.
		void SetDynamicValues(std::vector<std::pair<uint32_t, Values>> values);
		// Sets (value) or clears (nullopt) an object's per-instance value; every program with that slot reads it.
		void SetObjectValue(uint64_t objectId, const std::string &slot, std::optional<std::array<float, 4>> value);

		// The storage images (rows, constants and spans as the pool holds them; the value records rebuilt whole).
		void BuildStorage(ProgramStorage &out) const;
		// The dynamic and per-instance records alone (dynamicOffsets, dynamic, instanceRecords of `out`).
		void BuildValueRecords(ProgramStorage &out) const;

	  private:
		void Free(uint32_t row);

		Config m_config;
		std::deque<RuntimeProgram> m_programs; // stable addresses: hosts keep pointers to entries
		std::unordered_map<std::string, uint32_t> m_byKey;
		MaterialInstancePool m_instances;
		std::vector<uint32_t> m_uses; // per instance row
		struct Freeing {
			uint32_t row = 0;
			uint32_t commits = 0;
		};
		std::vector<Freeing> m_freeing;
		std::vector<std::pair<uint32_t, Values>> m_dynamicValues;
		std::map<uint64_t, Values> m_objectValues; // ordered: stable records
	};

} // namespace materials
