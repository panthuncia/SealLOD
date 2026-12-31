#pragma once

#include <optional>
#include <string>
#include <vector>

#include <pxr/usd/usdShade/material.h>

#include <BasicRenderer/Assets/Import/CLodCacheLoader.h>
#include "BasicRenderer/Assets/MaterialDescription.h"
#include "BasicRenderer/Assets/Material.h"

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
// Version 12: the USD converter's fingerprint (br::generated::kUsdConverterFingerprint, cmake/SourceFingerprint.cmake)
// after the version, so a manifest written by other conversion code is rebuilt; MaterialDescription::sourceFamily and
// extensionKind (a registered closure kind, P5b.5).
// Version 13: the material's source (Materials_Overhaul_Plan.md §11.5 OP9.6, Q2 (b)): an entry whose program is built from a
// UsdShade network or a MaterialX document stores that source (its kind, the network's nodes, the shader node, the document and
// material) after its row's description, so a replay binds the same program as a fresh import.
// Version 14 (CS2): a texture binding's resolved colour space (TextureAndConstant::sourceColorSpace), so a
// replay decodes as a fresh import; a network's UsdTransform2d without the v flips.
// Version 15 (CS2): the source file's last write time, so an edited source is imported again (0 when the identifier
// names no file, which is not checked).
// Version 16 (CS3): a source's own sides (MaterialGraphSource::twoSided).
// Version 17 (OP11.2b): a Skyrim source (a material under BRNifly's metadata, W139) stores its kind and argument block
// (org::materials::skyrim::WriteSkyrimMaterialArguments) after the row's description; a replay makes it from the row with
// the block's shader part (Material::CreateFromGraphSource).
// Version 18 (OP11.4b): MaterialDescription::skyrimTextures (the soft-light map and the environment mask) after the other bindings.
// Version 19 (OP11.5a): MaterialDescription::skyrimTextures' inner layer and back-light map (slots 6 and 7).
// Version 20 (OP11.5b): the Skyrim source's argument block is version 5 (its Community Shaders PBR record, read from BRNifly's
// brnifly:communityShadersPbr; the demo's fixtures only).
// Version 21 (AP1): a network names its nodes and types as MaterialX does, and the library's are orgm_ (br_ before); same layout.
// Version 22: a binding's factor and the OpenPBR parameters field by field, so two imports of one source write the same bytes.
// Version 23: a network's displacement (MaterialGraphSource::displacement); its height map and range are the row's.
// Version 24: OpenPBRMaterialParameters::transmissionThickness; the Skyrim source's argument block is version 6 (a Community
// Shaders record's subsurface).
// Version 25: transmissionDepth and subsurfaceRadius are in metres; same layout.
// Version 26: the stage's layer files after the source's write time; the manifest holds while none of them changes.
// Version 27: a texture's path is the file USD resolves it to (USDLoader::UsdAssetFile), not the authored text; same layout.
// Version 28: MaterialDescription::textureClampMode.
// Version 29: an entry is an assembly with the materials of its slots.
// Version 30: one assembly.
// Version 31: an assembly has a skeleton for each of its skeleton slots.
inline constexpr std::uint32_t kManifestVersion = 31;

struct AssemblyMaterialEntry {
	MaterialDescription material; // the row's description (and the program's, for an entry without a source)
	// A network or document source (OP9.6): kind, network, shaderNode, document and documentMaterial; no row, no textures.
	std::optional<MaterialGraphSource> source;
};

struct AssemblyEntry {
	org::clod::CLodCacheLoader::MeshCacheIdentity identity;
	std::vector<AssemblyMaterialEntry> palette; // by material slot
};

// Extracts the renderer-facing, texture-path-only description. No texture data is
// decoded, making this safe for the headless CLodCacheTool.
MaterialDescription ExtractMaterialDescription(const pxr::UsdShadeMaterial& material);
// The material's network or document source without loading anything (OP9.6; nullopt for a description-path material).
std::optional<MaterialGraphSource> ExtractMaterialGraphSource(const pxr::UsdShadeMaterial& material);

AssemblyMaterialEntry DescribeMaterial(const Material& material);
// All that the material is made of but its name: two with the same content look the same on the same geometry.
std::string MaterialContent(AssemblyMaterialEntry entry);

bool SaveAssemblyMaterialManifest(
	const std::string& sourceIdentifier,
	const AssemblyEntry& assembly,
	const std::vector<org::clod::CLodCacheLoader::SourceFile>& sourceFiles = {});

std::optional<AssemblyEntry> LoadAssemblyMaterialManifest(
	const std::string& sourceIdentifier);

} // namespace USDMaterialCache
