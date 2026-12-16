#pragma once
// A contributor's material program (docs/material/Materials_Cutover.md stage 11; Materials_Overhaul_Plan.md §5.3, §11.4 OP8.4).
// Contributor programs are the materials module's (Materials/ContributorProgram.h: materials::RegisterContributorProgram, any
// graph, full surfaces with records); BasicRenderer injects its host into them.

#include <memory>

#include <Materials/ContributorProgram.h>
#include <SlabCore/MaterialLibrary.h>
#include <SlabCore/MaterialProviders.h>

namespace br::render {

	using ContributorProgram = ::materials::ContributorProgram;

	// What BasicRenderer's own programs compile with, for materials::RegisterContributorProgram: the providers (the materials
	// module's registry as of the call, with the renderer's host inputs and the modules' provider libraries), the content programs'
	// compile options, the renderer's program source store (the generated folder and the archive the preprocess warms from) and
	// its program host interface's defines (and BR_SHADER_OMIT_DEBUG_INFO, as a program bin's, unless BR_PROGRAM_SHADER_DEBUG_INFO=1),
	// and known usage under the content options' name (`usageOptions` "content"; a contributor sets its `usageName`; W155).
	// The contributor's shader names its own program host. Thread-safe.
	struct ContributorProgramHost {
		std::shared_ptr<const slab::mg::ProviderRegistry> providers;
		::materials::ContributorOptions options;
	};
	ContributorProgramHost GetContributorProgramHost();

} // namespace br::render
