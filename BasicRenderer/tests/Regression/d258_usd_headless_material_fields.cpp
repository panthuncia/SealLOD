// The material the headless USD converter stores (USDMaterialCache::ExtractMaterialDescription) is the one the importer makes: a
// cached load draws what a fresh one does. Here the fields beyond the metallic-roughness core.
// Exit codes: 0 pass, 1 the bug is there, 2 the setup or a control is broken. CPU only: textures are named, never loaded.

#include "rev_test_support.h"

#include "Assets/Import/USD/USDImportState.h"
#include "Assets/Import/USD/USDMaterialShaders.h"

#include <BasicRenderer/Assets/Import/USDMaterialCache.h>

#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdShade/material.h>

#include <stdexcept>

namespace {
constexpr const char* kStage = R"(#usda 1.0
(
    metersPerUnit = 1
)
def Material "Coated"
{
    token outputs:surface.connect = </Coated/S.outputs:surface>
    def Shader "S"
    {
        uniform token info:id = "UsdPreviewSurface"
        color3f inputs:diffuseColor = (0.2, 0.4, 0.6)
        float inputs:roughness = 0.3
        float inputs:ior = 1.8
        float inputs:clearcoat = 0.7
        float inputs:clearcoatRoughness = 0.2
        float inputs:occlusion.connect = </Coated/Ao.outputs:r>
        token outputs:surface
    }
    def Shader "Ao"
    {
        uniform token info:id = "UsdUVTexture"
        asset inputs:file = @ao.png@
        float2 inputs:st.connect = </Coated/St.outputs:result>
        float outputs:r
    }
    def Shader "St"
    {
        uniform token info:id = "UsdPrimvarReader_float2"
        string inputs:varname = "st"
        float2 outputs:result
    }
}
)";

int Run(const std::filesystem::path&)
{
	const pxr::UsdStageRefPtr stage = pxr::UsdStage::CreateInMemory();
	if (!stage->GetRootLayer()->ImportFromString(kStage)) throw std::runtime_error("the stage does not parse");
	const pxr::UsdShadeMaterial material(stage->GetPrimAtPath(pxr::SdfPath("/Coated")));
	const MaterialDescription live = USDLoader::ParseUsdShadeMaterial(material, {}, stage, false, false);
	const MaterialDescription stored = USDMaterialCache::ExtractMaterialDescription(material);
	const double f0 = (0.8 / 2.8) * (0.8 / 2.8);
	if (!rev::Control(live.aoMap.sourcePath.ends_with("ao.png") && live.materialModel == MaterialModel::OpenPBR && std::fabs(live.openPBR.coatWeight - 0.7f) < 1e-6f &&
				std::fabs(live.openPBR.coatRoughness - 0.2f) < 1e-6f && std::fabs(live.resolvedSpecularF0.y - f0) < 1e-5,
			"the importer reads the occlusion, the coat and the index of refraction") ||
		!rev::Control(stored.diffuseColor.y == live.diffuseColor.y && stored.roughness.factor.Get() == live.roughness.factor.Get(), "both read the core's constants")) {
		return rev::kBroken;
	}
	int result = rev::kPass;
	const auto expect = [&](bool same, const char* what) {
		if (same) return;
		std::printf("BUG D258: the stored material's %s is not the importer's\n", what);
		result = rev::kBug;
	};
	expect(stored.name == live.name, "name");
	expect(stored.aoMap.sourcePath == live.aoMap.sourcePath && stored.aoMap.uvSetName == live.aoMap.uvSetName && stored.aoMap.channels == live.aoMap.channels &&
			stored.aoMap.sourceColorSpace == live.aoMap.sourceColorSpace, "occlusion texture");
	expect(stored.materialModel == live.materialModel, "model");
	expect(stored.openPBR.coatWeight == live.openPBR.coatWeight && stored.openPBR.coatRoughness == live.openPBR.coatRoughness, "coat");
	expect(stored.resolvedSpecularF0.x == live.resolvedSpecularF0.x && stored.resolvedSpecularF0.y == live.resolvedSpecularF0.y &&
			stored.resolvedSpecularF0.z == live.resolvedSpecularF0.z, "specular reflectance");
	return result;
}
}

int main() { return rev::Main("d258_usd_headless_material", Run); }
