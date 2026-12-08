#pragma once

#include <optional>
#include <string>
#include <vector>

#include <pxr/usd/usdShade/material.h>

#include <BasicRenderer/Assets/Import/CLodCacheLoader.h>
#include "BasicRenderer/Assets/MaterialDescription.h"

namespace USDMaterialCache {

// Version 6 invalidates manifests that can replay pre-skinning-aware CLod
// assembly identities. The manifest fast path bypasses USD extraction, so its
// version must advance whenever the assembly payload ABI advances.
// Version 7 adds MaterialDescription::uvTransform to the serialized material.
// Version 8 adds the source fields material lowering reads (identity, semantic family, surface flags, diagnostic reason,
// resolved and legacy specular, gloss convention), so a replayed manifest lowers to the same slab program.
// Version 9 adds MaterialDescription::additionalTextures (a slab program's binding-span textures, P3.3).
// Version 10: UsdPreviewSurface ior, specular workflow, clearcoat and UsdTransform2d are read (P5.3).
// Version 11: glints as slab glint parameters (MaterialDescription::glint, P5b.2).
// Version 12: the import converter's fingerprint (br::generated::kImportConverterFingerprint, cmake/SourceFingerprint.cmake)
// after the version, so a manifest written by other conversion code is rebuilt; MaterialDescription::sourceFamily and
// extensionKind (a registered closure kind, P5b.5).
inline constexpr std::uint32_t kManifestVersion = 12;

struct AssemblyMaterialEntry {
	CLodCacheLoader::MeshCacheIdentity identity;
	MaterialDescription material;
};

// Extracts the renderer-facing, texture-path-only description. No texture data is
// decoded, making this safe for the headless CLodCacheTool.
MaterialDescription ExtractMaterialDescription(const pxr::UsdShadeMaterial& material);

bool SaveAssemblyMaterialManifest(
	const std::string& sourceIdentifier,
	const std::vector<AssemblyMaterialEntry>& entries);

void RemoveAssemblyMaterialManifest(const std::string& sourceIdentifier);

std::optional<std::vector<AssemblyMaterialEntry>> LoadAssemblyMaterialManifest(
	const std::string& sourceIdentifier);

} // namespace USDMaterialCache
