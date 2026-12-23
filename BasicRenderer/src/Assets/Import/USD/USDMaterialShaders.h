#pragma once

// UsdShade materials (USDMaterialShaders.cpp): the part of the material conversion only a USD file reaches. The shared part,
// which converted NIFs take too, is USDMaterialConversion.h.

#include "Assets/Import/USD/USDImportState.h"

namespace USDLoader {
    // A material's description from its UsdPreviewSurface or OpenPBR surface shader and the textures connected to it.
    MaterialDescription ParseUsdShadeMaterial(const pxr::UsdShadeMaterial& material, const std::string& directory,
        const pxr::UsdStageRefPtr& stage, bool isUSDZ, bool loadMaterialTextures);
    // The displacement part of ParseUsdShadeMaterial: the surface shader's displacement input, then the material's displacement
    // output, into `row`'s height map, parallax scale and range. The headless extractor (USDMaterialCache.cpp) reads it alone.
    void ReadUsdDisplacement(const pxr::UsdShadeMaterial& material, const pxr::UsdStageRefPtr& stage, bool loadMaterialTextures,
        MaterialDescription& row);
    // Loads the opacity texture of a stored description whose slot reads a channel other than red with every channel kept, as
    // ParseUsdShadeMaterial does; LoadSourcePathTextures then leaves it. An opacity map loaded as one keeps its red alone.
    void LoadPackedOpacityTexture(MaterialDescription& result, const pxr::UsdStageRefPtr& stage, bool loadMaterialTextures);
    // The material's network or document source (OP9.6, USDMaterialNetwork.h), if it has one, into `record`, with the UV sets and
    // streams it reads: the program is built from it, and the description stays the row's.
    void ReadUsdMaterialSource(const pxr::UsdShadeMaterial& material, const pxr::UsdStageRefPtr& stage, bool loadMaterialTextures,
        MaterialTemplateRecord& record);
    // Loads the textures a network or document source reads (OP9.6) into its `textures`, keyed by the source's file names.
    void LoadMaterialGraphSourceTextures(MaterialGraphSource& source, const pxr::UsdStageRefPtr& stage, bool loadMaterialTextures);
}
