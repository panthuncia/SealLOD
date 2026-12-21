// ShaderSlotsRewrite <preprocessed.hlsl> <entry> <out.hlsl>: the BRSL step PSOManager runs between DXC's -P and the compile
// (PSOManagerShaderBuild::PreprocessBundle): prune from the entry point, then rewrite each slot call to its root constant
// token, with PSOManager's leftover prefixes. One stage, as a compute bundle has. scripts/material_program_compile_time.py
// drives it to time a material program's compile offline with the store's exact text.
#include <ORGModuleServices/ShaderSlots/ShaderSlots.h>

#include <cstdio>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>

int main(int argc, char** argv)
{
	if (argc != 4) {
		std::fprintf(stderr, "usage: ShaderSlotsRewrite <preprocessed.hlsl> <entry point> <out.hlsl>\n");
		return 2;
	}
	std::ifstream in(argv[1], std::ios::binary);
	if (!in) {
		std::fprintf(stderr, "cannot read %s\n", argv[1]);
		return 2;
	}
	std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	if (text.size() >= 3 && text.compare(0, 3, "\xEF\xBB\xBF") == 0) text.erase(0, 3);
	text.resize(org::services::slots::GetNormalizedShaderSourceSize(text.data(), text.size()));
	try {
		// PSOManager.cpp BrslScanOptions.
		const org::services::slots::ScanOptions options{ { "Builtin::", "CLod::", "Vsm::", "CLodRt::", "CLodIn::", "VsmIn::", "Oit::", "OitIn::",
			"Cortao::", "Stochastic::", "StochasticIn::", "Terrain::", "Materials::" } };
		auto prepared = org::services::slots::PrepareShaderSourceForEntryPoint(text, argv[2]);
		const auto map = org::services::slots::BuildReplacementMap(prepared.mandatoryIDs, prepared.optionalIDs, options);
		std::string final = org::services::slots::FinalizePreparedShaderSource(prepared, map, options);
		if (final.empty()) final = text;
		std::ofstream(argv[3], std::ios::binary).write(final.data(), static_cast<std::streamsize>(final.size()));
		std::printf("pruned=%d fallback=%d slots=%zu bytes_in=%zu bytes_out=%zu\n", prepared.diagnostics.pruningApplied ? 1 : 0,
			prepared.diagnostics.usedFallbackRewrite ? 1 : 0, prepared.mandatoryIDs.size() + prepared.optionalIDs.size(), text.size(),
			final.size());
	} catch (const std::exception& error) {
		std::fprintf(stderr, "rewrite failed: %s\n", error.what());
		return 1;
	}
	return 0;
}
