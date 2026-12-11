#pragma once
// A contributor's material program (docs/material/Materials_Cutover.md stage 11; plan §5.3).

#include <cstdint>
#include <string>
#include <vector>

#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include <SlabCore/MaterialLibrary.h>

namespace br::render {

	// A contributor's program (Materials_Cutover.md stage 11, plan §5.3): a pass outside material evaluation (SARP grass) that
	// calls a program's kernel with its own fetch. It has no material rows and no place in the program table: its shader defines
	// MATERIALS_PROGRAM_HOST_FILE (its host, materialProgram.hlsli's interface) and serves the instance's constant block and
	// binding roles itself.
	struct ContributorProgram {
		bool ok = false;
		std::string error;
		uint64_t key = 0;                                  // the generated file's key
		std::vector<org::modules::PipelineShaderDefine> defines; // MATERIAL_PROGRAM_FILE, MATERIAL_PROGRAM, MATERIALS_KERNEL_FIT=1
		std::vector<uint32_t> block;                       // the instance's constant block, as 32-bit words, padded to 16 bytes
		std::vector<std::string> roles;                    // per binding role, its texture file (the arguments' slot files)
		// The per-instance values the program reads ("instance.*" inputs, e.g. alphaCutoffInput): name and byte offset in the
		// per-instance record. The host's MaterialsHostLoadDynamicRow returns the 16 bytes holding each.
		struct InstanceSlot {
			std::string name;
			uint32_t offset = 0;
		};
		std::vector<InstanceSlot> instanceSlots;
	};
	// Builds br_openpbr_surface for the arguments, compiles it with the content providers and options, and writes its file as
	// WriteContentProgramSource does. Deterministic: the same arguments give the same key, defines and block. Thread-safe.
	ContributorProgram RegisterContributorProgram(const slab::mg::library::OpenPBRSurfaceArguments& arguments);

} // namespace br::render
