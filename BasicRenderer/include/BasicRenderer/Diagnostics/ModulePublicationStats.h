#pragma once
// The module publication service's counts (docs/material/Module_Resource_Ownership.md §8), for hosts and the demo's
// module.publications command.

#include <cstdint>
#include <optional>

namespace br::diagnostics {

	struct ModulePublicationStats {
		uint32_t families = 0;
		uint32_t groups = 0;
		uint64_t posts = 0;              // Post and PostGroup calls
		uint64_t roots = 0;              // roots posted (a post that changed no version posts none)
		uint64_t versions = 0;           // family versions posted with new contents
		uint64_t acknowledged = 0;       // newest root revision acknowledged
		bool validating = false;         // BR_MODULE_PUBLICATION_VALIDATE=1: the frame counts below are kept
		uint64_t framesValidated = 0;
		uint64_t groupsValidated = 0;    // group checks over those frames
		uint64_t postsBound = 0;         // distinct group posts frames bound
		uint64_t growths = 0;            // capacity changes frames bound
		uint64_t mixed = 0;              // group checks that found families of different posts, or a version no post named
		uint64_t resolverMismatches = 0; // resolvers that did not resolve the version the frame's state names
		uint64_t unchecked = 0;          // group checks whose post had left the history
	};

	// The running renderer's service's counts; empty when there is none.
	std::optional<ModulePublicationStats> CurrentModulePublicationStats();

}
