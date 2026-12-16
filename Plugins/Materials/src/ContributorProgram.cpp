#include "Materials/ContributorProgram.h"

#include <algorithm>
#include <cstring>
#include <string_view>

#include "Materials/MaterialEvaluation.h"
#include "Materials/ProgramSourceStore.h"
#include "SlabCore/MaterialHlsl.h"

namespace materials {

	ContributorProgram RegisterContributorProgram(const slab::mg::MaterialGraph &graph, const slab::mg::ProviderRegistry &providers,
												  const ContributorOptions &options) {
		ContributorProgram result;
		if (!options.store) {
			result.error = "no program source store";
			return result;
		}
		const slab::mg::CompileResult compiled = slab::mg::CompileMaterial(graph, providers, options.compile);
		if (!compiled.Ok() || slab::mg::HasErrors(compiled.diagnostics) || compiled.proxy) {
			result.error = "the program does not compile";
			for (const auto &diagnostic : compiled.diagnostics) result.error += "; " + diagnostic.message;
			return result;
		}
		const slab::mg::Program &program = *compiled.program;
		if (!program.fitted || program.fits.empty()) {
			result.error = "the program has no fit plans (the kernel needs them)";
			return result;
		}
		const slab::mg::GeneratedProgram source = slab::mg::GenerateProgramHlsl(program, providers);
		if (!source.ok) {
			result.error = "the program's HLSL was not generated";
			return result;
		}
		const ProgramSourceStore::Written written = options.store->Ensure(source);
		if (!written.ok) {
			result.error = "cannot write the program's file: " + written.error;
			return result;
		}
		if (!written.archiveError.empty()) {
			result.error = "cannot archive the program's file: " + written.archiveError;
			return result;
		}
		// Known usage (W155), as ProgramRuntime::Register records a content program's.
		if (!options.usageOptions.empty())
			options.store->RecordUsage(ProgramSourceStore::MakeUsage(program, source, graph, options.usageName, options.usageOptions, false));
		// A program bin's defines without the bin's entry, then the host's (the contributor names its own program host).
		result.defines = evaluation::ProgramBinDefines(written.includePath, source.ns);
		std::erase_if(result.defines, [](const org::modules::PipelineShaderDefine &d) { return d.name == L"MATERIALS_EVALUATE_PROGRAM"; });
		for (const auto &define : options.hostDefines) {
			if (define.name != L"MATERIALS_PROGRAM_HOST_FILE") result.defines.push_back(define);
		}
		// The record a pixel may write (the high preset's, as a bin's: ProgramRuntime::Add); a program whose every pixel is simple
		// writes none, and its contributor's write needs no record targets.
		result.recordWords = program.surface.maySimple ? 0u : (program.fits.front().recordBytes + 3u) / 4u;
		result.closures = program.fits.front().plan.after.closures;
		if (options.records && result.recordWords != 0u)
			result.defines.push_back({ L"MATERIALS_CONTRIBUTOR_RECORD_WORDS", std::to_wstring(result.recordWords) + L"u" });
		result.key = source.key;
		result.includePath = written.includePath;
		const std::vector<uint8_t> &block = compiled.instance.block;
		result.block.assign((block.size() + 15u) / 16u * 4u, 0u);
		if (!block.empty()) std::memcpy(result.block.data(), block.data(), block.size());
		for (const auto &binding : compiled.instance.bindings) result.roles.push_back(binding.file);
		for (const auto &slot : program.Constants(slab::mg::ConstantClass::PerInstance).slots) result.instanceSlots.push_back({ slot.name, slot.offset });
		result.unboundNames = compiled.unboundNames;
		result.program = compiled.program;
		result.ok = true;
		return result;
	}

} // namespace materials
