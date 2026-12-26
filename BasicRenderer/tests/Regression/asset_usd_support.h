// Shared by the asset_ tests that import USD text as the loader gives it to the renderer. CPU only.
#pragma once

#include "rev_test_support.h"

#include <BasicRenderer/Assets/USD/USDLoader.h>

#include <optional>
#include <string>

namespace asset {

inline constexpr const char* kUsdHeader = "#usda 1.0\n(\n    defaultPrim = \"Root\"\n    metersPerUnit = 1\n    upAxis = \"Y\"\n)\n\n";

// The attributes of rev::UsdGrid(1), a flat 4 x 4 grid over [0, 1]^2, for a mesh prim of one's own.
inline std::string GridAttributes()
{
	const std::string text = rev::UsdGrid(1.0f);
	const std::size_t begin = text.find("{\n") + 2u;
	return text.substr(begin, text.rfind('}') - begin);
}

inline std::optional<br::import::ImportedAssetPayload> Import(const std::string& name, const std::string& text)
{
	br::import::ImportSettings settings{};
	settings.loadMaterialTextures = false;
	USDLoader::InMemoryStageOptions options;
	options.sourceIdentifier = name;
	options.layerIdentifierHint = name;
	options.allowWholeAssetAssembly = false;
	return USDLoader::LoadImportedAssetFromUsdBytes(text, options, settings);
}
}
