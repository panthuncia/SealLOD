#pragma once

// A content program's coverage as a MaterialCoverage (BasicRenderer/Assets/MaterialCoverage.h): shared by the material table's
// rows (MaterialManager::ApplyContentCoverage) and ContentMaterialCoverage, which the preprocessor's micromap bake calls, so both
// compute the same coverage and opacity micromap identity.

#include "BasicRenderer/Assets/MaterialCoverage.h"

#include <ORGMaterials/Graph/MaterialCoverage.h>
#include <ORGMaterials/Graph/MaterialProgram.h>

#include <array>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>

class TextureAsset;

namespace br::render {

	// The program's coverage with the row's reads resolved to textures; nullopt when a read has none (the material table then
	// keeps the description's row).
	std::optional<MaterialCoverage> ProgramMaterialCoverage(const org::materials::graph::Program& program, const org::materials::graph::CoverageRow& row,
		std::span<const std::shared_ptr<TextureAsset>> textures);

	// Whether two coverages compute the same alpha test: as MaterialManager compares a program's row with the description's.
	bool SameMaterialCoverage(const MaterialCoverage& a, const MaterialCoverage& b);

	// Each read's texture: the instance's binding for the read's role, looked up in the converted description's files.
	std::array<std::shared_ptr<TextureAsset>, org::materials::graph::kMaxCoverageReads> CoverageRowTextures(const org::materials::graph::CoverageRow& row,
		const org::materials::graph::Instance& instance, const std::map<std::string, std::shared_ptr<TextureAsset>>& files);

} // namespace br::render
