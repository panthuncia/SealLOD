#pragma once
// Contributor programs (Materials_Overhaul_Plan.md §11.4, OP8.4; plan §5.3): a pass outside material evaluation (a surface
// contributor: grass, hair, the example contributor) that calls a program's fitted kernel with its own fetch and writes the pixel
// through materials.surface.write (MaterialsShaders/include/materialSurfaceWrite.hlsli). The program has no material rows and no
// place in a host's program table: the contributor's shader names its own program host (MATERIALS_PROGRAM_HOST_FILE,
// materialProgram.hlsli's interface; the inline storage variant serves the instance's block) and serves the binding roles itself.
//
// Any graph: a full surface (several closures under Mix and Layer, covers, extensions) within the high preset's budget. A program
// whose pixels may be complex reports its record words; the contributor then stores the fitted form with a record from the pool's
// tail (MaterialsWriteSurfaceForm, materialSurfaceWriteForm.hlsli), and its pass declares the record targets as well
// (SurfaceContract.h kRecordWriteInterface). A program whose every pixel is simple (one slab) needs neither.
//
// The host injects what its own programs compile with: the provider registry (its host inputs and the modules' libraries), the
// compile options (families, budget presets) and the source store its program files are written to and archived in, and the
// defines its program host interface adds to a program's shaders. A contributor's program host answers the inputs the program
// reads from its own data (a Stream read included); Materials needs nothing more.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <ORGModuleServices/Modules/ModulePipelineService.h>

#include "SlabCore/MaterialCompiler.h"
#include "SlabCore/MaterialGraph.h"
#include "SlabCore/MaterialProviders.h"

namespace materials {

	class ProgramSourceStore;

	struct ContributorOptions {
		slab::mg::CompileOptions compile;
		// Where the program's file is written and archived, as the host's own programs' (required).
		ProgramSourceStore *store = nullptr;
		// Appended to the program's defines: the host's program interface defines (its MATERIALS_PROGRAM_HOST_FILE excepted: the
		// contributor names its own host) and its compile switches.
		std::vector<org::modules::PipelineShaderDefine> hostDefines;
		// The contributor's pass stores records (MaterialsWriteSurfaceForm and the record targets). Without it, a program whose
		// pixels may be complex is still compiled, and its contributor writes the fitted form's first closure as one slab
		// (MaterialsWriteSurface: the form before OP8.4, which grass and hair use); recordWords is reported either way.
		bool records = false;
		// Known usage (ProgramSetArchive.h; Materials_Cutover.md W155): the host's name for `compile` (as ProgramSource::options names
		// a content program's), and the name the program is recorded under (diagnostics). With a name for the options, the
		// program's graph is recorded through the store as Register records a content program's, so the host's offline compile
		// builds the program again after a generator or compiler change, and a contributor's pipelines recorded with its old file
		// are compiled again with the new one (the host's replay). Empty: nothing recorded.
		std::string usageOptions;
		std::string usageName = "contributor";
	};

	struct ContributorProgram {
		bool ok = false;
		std::string error;
		uint64_t key = 0;        // the generated file's key
		std::string includePath; // "MaterialsPrograms/p_<key>.hlsli"
		// MATERIAL_PROGRAM_FILE, MATERIAL_PROGRAM, MATERIALS_KERNEL_FIT=1, the host's defines, and for a program with records
		// MATERIALS_CONTRIBUTOR_RECORD_WORDS (its record words; only with ContributorOptions::records). No MATERIALS_EVALUATE_PROGRAM: the pass is not a bin.
		std::vector<org::modules::PipelineShaderDefine> defines;
		std::vector<uint32_t> block;    // the instance's constant block, as 32-bit words, padded to 16 bytes
		std::vector<std::string> roles; // per binding role, its texture file (the graph's image files)
		// The per-instance values the program reads ("instance.*" inputs): name and byte offset in the per-instance record. The
		// contributor's MaterialsHostLoadDynamicRow returns the 16 bytes holding each.
		struct InstanceSlot {
			std::string name;
			uint32_t offset = 0;
		};
		std::vector<InstanceSlot> instanceSlots;
		// The high preset's record words (0: every pixel is simple, MaterialsWriteSurface's slab path suffices) and closures after
		// its fit.
		uint32_t recordWords = 0;
		uint32_t closures = 0;
		// Names the link left unbound: a later provider registration under one of them changes the program (ProviderDependents).
		std::vector<std::string> unboundNames;
		std::shared_ptr<const slab::mg::Program> program;
	};

	// Compiles `graph` against `providers` with the options, generates its HLSL and writes its file through the store. A proxy (a
	// required value missing) or a compile error is returned as an error, not a program. Deterministic: the same graph, providers
	// and options give the same key, defines and block. Thread-safe as the store is.
	ContributorProgram RegisterContributorProgram(const slab::mg::MaterialGraph &graph, const slab::mg::ProviderRegistry &providers,
												  const ContributorOptions &options);

} // namespace materials
