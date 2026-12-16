#pragma once
// The program-set archive (Materials_Overhaul_Plan.md §11.5 OP9.7; OD9 as amended by OP9 Q2 (b)): the set of programs an offline
// compile built for a host, kept beside the host's compile manifest (the program files' archive root, ProgramSourceStore).
//
//   - Per program: its identity (the program hash), its generated file and namespace, its source (the material graph it compiles
//     from, SlabCore MaterialGraphSerial.h, with the host's name for the compile options it compiled with), and the variants the
//     offline compile built for it (ProgramVariantBits).
//   - The compiled side's identity (ProgramSetIdentity): the HLSL generator's version, the compiler's identity version and the
//     registered closure and extension kinds. The provider libraries registered when it was written are listed.
//   - The sets a runtime starts with: the provider resource sets' union, and the displacement and coverage dispatches' cases.
//
// A runtime reads the sets (ProgramSourceStore) only from an archive whose compiled side is its own: another generator, compiler
// or kind set is rejected with the reason, never misread, and the next offline compile rebuilds it. The sources stay readable
// across those changes (they are graphs, not generated text), so an offline compile after a generator or compiler change
// compiles every archived program again without the content that made it. Another archive format version is not read at all.
//
// Known usage: a runtime records each program it registers as a usage file (MaterialsPrograms/usage/u_<identity>.bin, one entry
// in the archive's entry format), which the next offline compile folds into the archive and deletes. So programs only a runtime
// makes (a script's document, an importer's content the offline compile is not given) are compiled offline too. An entry no
// runtime and no content has refreshed for kProgramSetKeepGenerations offline compiles is dropped.
//
// CPU-only and free of renderer types.

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace slab::mg {
	class ProviderRegistry;
	struct Program;
} // namespace slab::mg

namespace materials {

	// 1: OP9.7. 2: CS1 (an entry carries its program's link, ProgramSetEntry::bound and unbound; W148).
	inline constexpr uint32_t kProgramSetArchiveVersion = 2;
	inline constexpr const char *kProgramSetArchiveFile = "program_set.bin";
	inline constexpr const char *kProgramUsageDirectory = "usage";
	// How many offline compiles an entry survives without being seen (in the content given or a runtime's usage).
	inline constexpr uint32_t kProgramSetKeepGenerations = 4;

	struct ProgramSetIdentity {
		uint32_t generator = 0; // slab::mg::kHlslGeneratorVersion
		uint32_t compiler = 0;  // slab::mg::kMaterialCompilerVersion
		uint64_t kinds = 0;     // the registered closure and extension kind schemas (node, kind, version)
		bool operator==(const ProgramSetIdentity &) const = default;
	};
	// This process's (its kinds as registered now).
	ProgramSetIdentity CurrentProgramSetIdentity();
	// "generator 16 (this build 17)", ...; empty when equal.
	std::string DescribeProgramSetMismatch(const ProgramSetIdentity &archived, const ProgramSetIdentity &current);

	// The variants an offline compile built for a program (beside its evaluation shader).
	enum ProgramVariantBits : uint32_t {
		kProgramVariantReyes = 1u << 0,          // displacing: the Reyes fetch variant, and a displacement case
		kProgramVariantVoxel = 1u << 1,          // two-sided: the voxel fetch variant
		kProgramVariantRayHit = 1u << 2,         // the ray hit variant
		kProgramVariantDebug = 1u << 3,          // the host's debug dimensions
		kProgramVariantForward = 1u << 4,        // blended: the forward buckets' pipelines
		kProgramVariantCoverageBuckets = 1u << 5, // programmable coverage: its coverage buckets' pipelines
		kProgramVariantCoverageCase = 1u << 6,   // a coverage dispatch case
		kProgramVariantPathTrace = 1u << 7,      // the path tracer's closest hit
	};

	struct ProgramSetEntry {
		uint64_t identity = 0;   // the program hash
		std::string fileName;    // p_<identity>.hlsli
		std::string ns;          // the generated namespace
		// A material it was made for (diagnostics only). Of the materials an offline compile saw giving the program, the smallest by
		// name, then options, then graph bytes; `options` and `source` are that material's, so archives are byte-comparable (D94).
		std::string name;
		std::string options;     // the host's name for the compile options (the host maps it back)
		bool hostDebug = false;  // the host's evaluation debug dimensions (a terrain binding)
		std::string source;      // the material graph (slab::mg::SerializeMaterialGraph)
		uint32_t variants = 0;   // ProgramVariantBits
		uint32_t lastSeen = 0;   // the archive generation that last saw it
		// The program's link (slab::mg::Program::providerVersions and unboundProviders; W148): the providers it bound, with their
		// versions, and the names it left unbound. An offline compile compiles the source against the registry that binds exactly
		// these (ProgramSetLinkMatches), not against each registry until one reproduces the identity.
		std::vector<std::pair<std::string, uint32_t>> bound;
		std::vector<std::string> unbound;
	};

	// An entry's link from its compiled program (ProgramSetEntry::bound and unbound).
	void SetProgramSetLink(ProgramSetEntry &entry, const slab::mg::Program &program);
	// Whether `registry` binds exactly the entry's link: each bound provider registered at its version, and no unbound name
	// registered. The registry an offline compile reproduces the entry's program with (W148).
	bool ProgramSetLinkMatches(const ProgramSetEntry &entry, const slab::mg::ProviderRegistry &registry);

	struct ProgramSetArchive {
		ProgramSetIdentity identity;
		uint32_t generation = 0;            // offline compiles that wrote it
		std::vector<std::string> providers; // the provider registrations when written: "name@version" (recorded, not checked)
		std::vector<ProgramSetEntry> programs;
		std::vector<std::string> resources; // the provider resource sets' union, sorted
		std::string displacementSet;        // one line per case: "<case> <include> <namespace> <slice key>"
		std::string coverageSet;            // one line per case: "<case> <include> <namespace>"
	};

	struct ProgramSetRead {
		// Null: no file, or not readable as this format version (`rejected` then says why, empty for no file).
		std::optional<ProgramSetArchive> archive;
		// Set when the archive's compiled side is not `expected` (the archive is returned: its sources are still readable).
		std::string rejected;
		bool Accepted() const { return archive && rejected.empty(); }
	};
	ProgramSetRead ReadProgramSetArchive(const std::filesystem::path &file, const ProgramSetIdentity &expected);
	// Writes through a temporary and a rename.
	bool WriteProgramSetArchive(const std::filesystem::path &file, const ProgramSetArchive &archive, std::string &error);

	// One usage file: an entry with the identity of the compiled side that made it.
	std::string SerializeProgramUsage(const ProgramSetEntry &entry, const ProgramSetIdentity &identity);
	std::optional<ProgramSetEntry> DeserializeProgramUsage(std::string_view bytes, ProgramSetIdentity &identity, std::string &error);

} // namespace materials
