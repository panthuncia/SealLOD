#pragma once
// The program runtime (Materials_Overhaul_Plan.md §11.1, OP6b.2; OD20): what depends only on programs and instances, with no
// material row, geometry representation or consumer pipeline in it. A host keeps those (BasicRenderer: BrMaterialProgramTable)
// and drives the runtime from its own thread; the runtime is not thread-safe.
//
//   - Programs, one entry per generated program, keyed by its file name (GeneratedProgram::fileName). An entry's index is the
//     program's slot (MaterialsInstanceRow::program) and is never reused: a retired program's key is forgotten, so binding it
//     again makes a new entry. A program with no instance for `retireIdleCommits` commits retires (Tick).
//   - Instances: rows of a MaterialInstancePool, named by opaque handles (InstanceHandle: the row and the row's generation)
//     and reference counted by the host's uses (Retain, Release). The last release frees the row after `instanceGraceCommits`
//     commits (0: at once), so storage a frame still binds is not reused under it; freeing bumps the row's generation, so every
//     call refuses a handle kept past it, even after another instance took the row.
//   - Values: per-frame dynamic values per instance (the host maps its material rows to instances and sets them), and
//     per-instance values per object (its stable id) and slot, for every program with that slot.
//   - Storage: the CPU images of what the kernel's load hooks read (BuildStorage), for the host to upload or publish.
//   - Program facts (OP6b.2c): registration through the host's ProgramSourceStore (the file, its archive, the displacement
//     and coverage cases), the per-instance footprint feedback offsets, the textures a displacing instance reads, the record
//     words per bin from the host's bins, and the stats.
//   - Coalescing (Materials_Fit.md §9, Materials_Cutover.md stage 5d): a family program whose pixels stay under a threshold
//     runs its instances on its smallest live superset in the family (Coalesce). An instance of a family program keeps its
//     family data (its block in the family's maximal layout and its textures by family role), from which the host asks for an
//     instance of the parent (AddFamilyInstance); which of its rows move is the host's.
//
// CPU-only and free of renderer types.

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "Materials/ComposePlans.h"
#include "Materials/MaterialBindingSpans.h"
#include "Materials/MaterialInstanceData.h"
#include "Materials/ModuleLog.h"
#include "SlabCore/MaterialFeedback.h"
#include "SlabCore/MaterialHlsl.h"
#include "SlabCore/MaterialProgram.h"

namespace materials {

	inline constexpr uint32_t kNoProgram = UINT32_MAX;
	// A footprint finer than any texture's top mip (log2 UV per pixel): a streaming client clamps it to mip 0.
	inline constexpr float kFinestFootprint = -32.0f;
	// A texture's footprint for a host's streaming: (the binding's streaming texture id, log2 UV per pixel).
	using TextureFootprint = std::pair<uint32_t, float>;

	class ProgramSourceStore;

	// A program as a host hands it over: the compiled program, the instance it was compiled with and its generated source.
	struct ProgramSource {
		std::string material; // the name it was bound under, for logs
		std::shared_ptr<const slab::mg::Program> program;
		slab::mg::Instance instance;
		slab::mg::GeneratedProgram source;
		// Known usage (ProgramSetArchive.h): the material graph the program compiles from, the host's
		// name for the compile options it compiled with, and whether it has the host's evaluation debug dimensions. With a graph,
		// Register records the program as known usage through the store, so the host's next offline compile builds it again,
		// whichever host registered it.
		std::shared_ptr<const slab::mg::MaterialGraph> graph;
		std::string options;
		bool hostDebug = false;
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
		std::string includePath;                 // its file's include path (MaterialsPrograms/p_<key>.hlsli)
		uint32_t displacementCase = 0;           // its displacement case (ProgramSourceStore.h), 0: none
		uint32_t coverageCase = 0;               // its coverage case (ProgramSourceStore.h: programmable coverage), 0: none
		bool proxy = false;                      // the host's proxy program (MarkProxy): never retires, never coalesces or parents
		// The compose pass's plans for its stored surface (ComposePlans.h; OP7.5, OP7.6): per source (the screen overlay's and
		// each SetComposeSources source's) under each operator.
		std::vector<ComposePlan> composePlans;
		// Coalescing (Coalesce).
		uint32_t pixels = 0;                     // its pixels at the last Coalesce
		uint32_t smallReadbacks = 0;             // Coalesce calls in a row under the threshold, with pixels
		uint32_t coalescedInto = kNoProgram;     // the family parent its rows run on
		bool InFamily() const { return source.program && source.program->family.valid; }
	};

	struct ProgramRuntimeStats {
		uint32_t programs = 0;          // not retired
		uint32_t retiredPrograms = 0;
		uint32_t coalescedPrograms = 0; // not retired, running on a family parent
		uint32_t instanceRows = 0;      // in the pool, in use or free
		uint32_t freeInstanceRows = 0;  // freed and not taken again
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
		std::vector<uint32_t> composePlans;             // the compose pass's plan table (ComposePlans.h), the live programs'
	};

	// An instance: its row in the pool and the generation the row had when the instance took it. Hosts keep it as it is: the
	// row is what GPU tables name (Row: MaterialsInstanceRow's index, a binding word's), and the runtime refuses a handle whose
	// row was freed since (IsLive false), whatever instance holds the row now. A default handle names no instance.
	class InstanceHandle {
	  public:
		InstanceHandle() = default;
		uint32_t Row() const { return m_row; }
		uint32_t Generation() const { return m_generation; }
		bool Valid() const { return m_row != UINT32_MAX; }
		friend bool operator==(const InstanceHandle &, const InstanceHandle &) = default;

	  private:
		friend class ProgramRuntime;
		InstanceHandle(uint32_t row, uint32_t generation) : m_row(row), m_generation(generation) {}
		uint32_t m_row = UINT32_MAX;
		uint32_t m_generation = 0;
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
		// A new entry for a program not found (the caller has checked Find). Its source must have compiled and been fitted. Its
		// include path is its source's; its displacement case DisplacementCase's.
		uint32_t Add(ProgramSource source);
		// The host's overlay sources the compose pass composes (OverlaySources.h; OP7.6): their ids and shapes. Every program's
		// plans are made for each of these; a change remakes them (the next BuildStorage's table).
		struct ComposeSource {
			uint32_t id = 0;
			slab::NormalForm shape;
		};
		void SetComposeSources(std::vector<ComposeSource> sources);
		// The program's entry: found by its key, else its file written through `store` (with its archive copy), its known usage
		// recorded when the source names its graph (ProgramSource::graph), and a new entry with the store's displacement case. `notes` gets what a host should log (a displacement case another program holds,
		// texture roles with no footprint base of their own).
		struct Registration {
			uint32_t program = kNoProgram; // kNoProgram: `error` says why
			bool added = false;
			std::string error;
			std::string archiveError; // the archive copy could not be written (a later offline compile will not warm the program)
			std::vector<std::pair<LogLevel, std::string>> notes;
		};
		Registration Register(ProgramSource source, ProgramSourceStore &store);
		// The host's proxy program (ProxyProgram.h): it never retires, never coalesces and is no family parent.
		void MarkProxy(uint32_t program) { m_programs.at(program).proxy = true; }
		// Entries never move: a host may keep a pointer to one.
		const RuntimeProgram &Program(uint32_t program) const { return m_programs[program]; }
		uint32_t ProgramCount() const { return static_cast<uint32_t>(m_programs.size()); }
		// One commit: counts idle commits of programs with no instance (the proxy and those in `keep` never idle), retires those
		// idle for retireIdleCommits and returns them, and frees instance rows whose grace has passed.
		std::vector<uint32_t> Tick(std::span<const uint32_t> keep = {});
		ProgramRuntimeStats Stats() const;
		// Whether a program `live` names stores 4-closure pixels (after its fit).
		bool HasFourClosures(const std::function<bool(uint32_t program)> &live) const;
		// The record words of each bin the host holds (bin, program), in `words` (sized by the host: its bin capacity; other bins 0).
		struct BinProgram {
			uint32_t bin = 0;
			uint32_t program = 0;
		};
		void BinRecordWords(std::span<const BinProgram> bins, std::vector<uint32_t> &words) const;

		// Instances (by handle). AddInstance returns an instance with no use: the host retains it for each place it keeps it.
		// Every call taking a handle refuses a stale one (IsLive false): false, kNoProgram, an empty or invalid result.
		InstanceHandle AddInstance(uint32_t program, const slab::mg::Instance &instance, const ResolveProgramTexture &resolve);
		// Repacks the instance's row in place with a new instance of `program` (the row's program or one of the same layout).
		bool ReplaceInstance(InstanceHandle handle, uint32_t program, const slab::mg::Instance &instance, const ResolveProgramTexture &resolve);
		// A new instance of `program` with the instance's data (MaterialInstancePool::Copy): `program` has the instance's program's
		// layout. Its footprint offsets are the instance's; it keeps no family data. No use: the host retains it.
		InstanceHandle CopyInstance(InstanceHandle handle, uint32_t program);
		bool Retain(InstanceHandle handle);
		// The last release frees the row (after the grace), which makes every handle of it stale. Releasing a live instance with
		// no use throws (a host's bookkeeping error); a stale handle is refused (false).
		bool Release(InstanceHandle handle);
		// Whether the handle names the instance its row holds: the row has not been freed since the handle was made.
		bool IsLive(InstanceHandle handle) const {
			return handle.Row() < m_generations.size() && m_generations[handle.Row()] == handle.Generation() && m_liveRows[handle.Row()];
		}
		uint32_t ProgramOf(InstanceHandle handle) const { return IsLive(handle) ? m_instances.Rows()[handle.Row()].program : kNoProgram; }
		uint32_t Uses(InstanceHandle handle) const { return IsLive(handle) ? m_uses[handle.Row()] : 0u; }
		// The runtime gates its program's generated code closes for the instance (slab::mg::ClosedGateMask of its constant block;
		// D193 (b)): a host batches instances by it, so a dispatch never mixes the gated code paths. 0 for a stale handle.
		uint32_t ClosedGates(InstanceHandle handle) const {
			return IsLive(handle) && handle.Row() < m_closedGates.size() ? m_closedGates[handle.Row()] : 0u;
		}
		uint32_t ClosedGates(uint32_t row) const { return row < m_closedGates.size() && Uses(row) != 0u ? m_closedGates[row] : 0u; }
		// The textures a displacing instance's displacement slice reads, each at kFinestFootprint: a dicer reads the top mip of
		// the height's resident window at once, before any footprint. Empty for a non-displacing one.
		std::vector<TextureFootprint> DisplacementTextures(InstanceHandle handle) const;
		// The host's named values' ranges (slab::mg::HostValueRanges: a renderer's displacement scale, a per-frame value), which the
		// displacement bounds of slices reading them follow: a change recomputes every live displacing instance's bound. Returns
		// whether any bound changed (the host republishes its rows). Cheap when the ranges are the ones held: call it per frame.
		bool SetHostValueRanges(slab::mg::HostValueRanges ranges);
		// The largest displacement a displacing instance's slice gives, in the slice's units (slab::mg::DisplacementBound of the
		// program over the instance's values and the host's ranges): what sizes a dicer's bounds and decides
		// its candidacy.
		// nullopt for a non-displacing instance, a stale handle, or a slice with no bound (Register notes it).
		std::optional<float> DisplacementBound(InstanceHandle handle) const {
			return IsLive(handle) ? DisplacementBound(handle.Row()) : std::nullopt;
		}
		std::optional<float> DisplacementBound(uint32_t row) const { return row < m_displacementBounds.size() ? m_displacementBounds[row] : std::nullopt; }
		// By row, for what the GPU reports per row (footprint and pixel readbacks): the row's uses (0: free, or freed after its
		// grace), its per-role footprint offsets (slab::mg::FeedbackOffsets, set when the instance is added or replaced) and
		// whether a role of it reads a streamed texture (a streaming texture id in its span).
		uint32_t Uses(uint32_t row) const { return row < m_uses.size() ? m_uses[row] : 0u; }
		const std::vector<float> *FeedbackOffsets(uint32_t row) const { return row < m_feedbackOffsets.size() ? &m_feedbackOffsets[row] : nullptr; }
		bool ReadsStreamedTextures(uint32_t row) const;
		bool IsInstance(uint32_t row) const { return row < m_instances.Rows().size(); }
		const MaterialInstancePool &Instances() const { return m_instances; }

		// Values. Dynamic values are replaced as a whole set: per instance, the material values the host's rows give it (stale
		// handles are skipped).
		void SetDynamicValues(std::vector<std::pair<InstanceHandle, Values>> values);
		// Sets (value) or clears (nullopt) an object's per-instance value; every program with that slot reads it.
		void SetObjectValue(uint64_t objectId, const std::string &slot, std::optional<std::array<float, 4>> value);
		// Sets (a record, PackOverlayRecord's) or clears (empty) an object's overlay opt-in (Materials/OverlaySources.h): the record
		// is keyed by (the object, kOverlayRecordProgram) in the per-instance record table.
		void SetObjectOverlay(uint64_t objectId, std::vector<std::array<uint32_t, 4>> record);
		bool HasObjectOverlays() const { return !m_objectOverlays.empty(); }

		// The storage images (rows, constants and spans as the pool holds them; the value records rebuilt whole).
		void BuildStorage(ProgramStorage &out) const;
		// The dynamic and per-instance records alone (dynamicOffsets, dynamic, instanceRecords of `out`).
		void BuildValueRecords(ProgramStorage &out) const;

		// Coalescing. The smallest live superset of `program` in its family (fewest extra optional inputs, then the lowest hash),
		// or kNoProgram: in the family, not displacing, not the proxy, not retired, not itself coalesced, and live by the host's
		// `live`. With `covers`, also covers(parent, program): the host can run the program's pixels on the parent (its
		// geometry variants live where the program's are).
		uint32_t FindFamilyParent(uint32_t program, const std::function<bool(uint32_t)> &live,
								  const std::function<bool(uint32_t parent, uint32_t child)> &covers = {}) const;
		struct CoalesceConfig {
			uint32_t pixels = 8192u; // the threshold; 0: off
			bool all = false;        // a test: every member with a parent coalesces, whatever its pixels
		};
		struct Coalescence {
			uint32_t program = 0, parent = 0, pixels = 0, parentPixels = 0;
		};
		// One pixel count readback: `pixels` per program (the host sums its bins). A live family program under the threshold at
		// two calls in a row (one with `all`) coalesces into its parent (FindFamilyParent with `covers`); larger members go first,
		// so a smaller one finds a parent that is not itself coalesced; a parent does not coalesce. A parent that retired
		// releases its children. Returns the new coalescences.
		std::vector<Coalescence> Coalesce(std::span<const uint32_t> pixels, CoalesceConfig config, const std::function<bool(uint32_t)> &live,
										  const std::function<bool(uint32_t parent, uint32_t child)> &covers);
		// Whether the instance keeps family data (an instance of a family program added with a family block).
		bool HasFamilyData(InstanceHandle handle) const { return IsLive(handle) && m_family.contains(handle.Row()); }
		// A new instance of `parent` from `family`'s family data (the parent's slots sit at the family's offsets, so its block is
		// the family block's first bytes; absent inputs take their neutral values). nullopt when the instance has no family data,
		// is stale, or the layouts do not nest. The new instance has no use: the host retains it.
		std::optional<InstanceHandle> AddFamilyInstance(uint32_t parent, InstanceHandle family);
		// Repacks `handle` (an instance of `parent`) from `family`'s family data; false when it cannot (either handle stale).
		bool ReplaceWithFamilyInstance(InstanceHandle handle, uint32_t parent, InstanceHandle family);

	  private:
		struct FamilyData {
			std::vector<uint8_t> block;
			std::vector<slab::mg::RoleBinding> bindings;
			std::vector<ProgramTextureBinding> textures; // by family role, resolved when the instance was added
		};
		void Free(uint32_t row);
		void NoteInstance(uint32_t row, uint32_t program, const slab::mg::Instance &instance, const ResolveProgramTexture &resolve, bool replace);
		std::optional<slab::mg::Instance> MakeFamilyInstance(uint32_t parent, const FamilyData &family) const;
		ResolveProgramTexture FamilyResolve(uint32_t parent, const FamilyData &family) const;

		Config m_config;
		std::deque<RuntimeProgram> m_programs; // stable addresses: hosts keep pointers to entries
		std::unordered_map<std::string, uint32_t> m_byKey;
		std::vector<ComposeSource> m_composeSources; // SetComposeSources
		// A program's compose plans: the screen overlay's, then each compose source's.
		std::vector<ComposePlan> MakeComposePlans(const slab::mg::Program &program) const;
		MaterialInstancePool m_instances;
		std::vector<uint32_t> m_uses;        // per instance row
		std::vector<uint32_t> m_generations; // per instance row: bumped when the row is freed
		std::vector<bool> m_liveRows;        // per instance row: an instance holds it (added, not yet freed)
		InstanceHandle Took(uint32_t row);   // a row an instance just took: its handle
		struct Freeing {
			uint32_t row = 0;
			uint32_t commits = 0;
		};
		std::vector<Freeing> m_freeing;
		std::vector<std::pair<uint32_t, Values>> m_dynamicValues;
		std::map<uint64_t, Values> m_objectValues; // ordered: stable records
		std::map<uint64_t, std::vector<std::array<uint32_t, 4>>> m_objectOverlays; // ordered: stable records
		std::vector<std::vector<float>> m_feedbackOffsets; // per instance row, per role
		std::vector<std::optional<float>> m_displacementBounds; // per instance row
		std::vector<uint32_t> m_closedGates;                    // per instance row (ClosedGates)
		slab::mg::HostValueRanges m_hostValueRanges;            // SetHostValueRanges
		// Per live row of a displacing program: its instance, to bound again when the host's ranges change.
		std::unordered_map<uint32_t, slab::mg::Instance> m_displacingInstances;
		std::optional<float> BoundOf(uint32_t program, const slab::mg::Instance &instance) const;
		std::unordered_map<uint32_t, FamilyData> m_family; // per instance row of a family program
	};

} // namespace materials
