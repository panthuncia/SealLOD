#pragma once

#include <cstdlib>
#include <DirectXMath.h>
#include <string>
#include <array>
#include <unordered_set>
#include <functional>
#include "BasicRenderer/Assets/Texture.h"
#include "BasicRenderer/Assets/MaterialBlendState.h"
#include <BasicRenderer/Extensions/ShaderBuffers.h>
#include <BasicRenderer/Pipeline/PSOFlags.h>
#include "BasicRenderer/Pipeline/RenderPhase.h"
#include <BasicRenderer/Assets/MaterialFlags.h>
#include "BasicRenderer/Assets/MaterialDescription.h"
#include "BasicRenderer/Assets/MaterialTextureStreaming.h"
#include "../../../generated/BuiltinRenderPasses.h"
#include "BasicRenderer/Assets/TechniqueDescriptor.h"
#include <map>
#include <memory>
#include <optional>
#include <ORGMaterials/Graph/MaterialLibrary.h>
#include <ORGMaterials/Graph/MaterialProcedurals.h>
#include <ORGMaterials/Skyrim/SkyrimMaterial.h>

class TextureFactory;

// What a graph-sourced material's program is made from (MaterialGraphSource::kind).
enum class MaterialGraphSourceKind : uint8_t {
    Gltf,     // the glTF importer's argument block: the library's glTF graph (org::materials::graph::library::BuildGltfMaterial)
    Network,  // a UsdShade network of MaterialX nodes (OP9.6): org::materials::graph::BuildSurfaceNetwork of `network` at `shaderNode`
    Document, // a MaterialX document a USD shader names by its sourceAsset (OP9.6): material `documentMaterial` of `document`,
              // loaded through the materials module's loader (ORGMaterialsMtlx, owner Q1)
    Skyrim,   // the Skyrim library's argument block (OP11.2b): org::materials::skyrim::BuildSkyrimMaterial of `skyrim`
              // (Material::CreateSkyrimShared)
};

// A material made from a source, not from a MaterialDescription (Materials_Overhaul_Plan.md §11.5 OP9.5, OP9.6, OD10; the
// source a content cache stores, Q2 (b)): the glTF importer's arguments, or the USD importer's network or document reference.
// Each texture the source names (a glTF slot's file, a network image's `file` value) is a key of `textures` (the importer's own
// keys); the program names the textures by the asset's file as a description's do (BuildMaterialGraphSourceGraph). A document's
// images are named by the loader's resolved paths, the keys of `textures` for that kind.
//
// The row (flags, technique, two-sidedness, the texture streaming set) is derived from the graph the program compiles from
// (org::materials::graph::DeriveMaterialRowTraits, Material::CreateFromGraphSource), and the alpha test's reads and micromap
// identity from the bound program's coverage row; a graph-sourced row has no fixed texture slots. So are the proxy's arguments and
// the record flags (EvaluateProxyArguments). `twoSided` is the mesh's: USD states the sides on the gprim, not the material.
// A network's or document's `row` names the material (name, source identity, semantic family, diagnostics) and is what
// ToCacheDescription returns; nothing that is drawn comes from it.
//
// A Skyrim source (OP11.2b) is the exception, until hosts edit the argument block natively (Materials_Cutover.md W266): its
// `row` is the full description the block was made from (SkyrimArgumentsFromDescription), so ToCacheDescription returns what
// a host's edit chain and the content caches start from, and the row's fixed data (texture slots, flags, the object Reyes height,
// the description coverage and its micromap identity) is the description's. Its program is built from `skyrim` alone, each read
// resolved at bind (BuildMaterialGraphSourceGraph: the asset's file, the base colour's alpha variation; the normal decode from
// the real format, MaterialManager::NormalizeContentNormalChannels). Its technique stays the description's (W267).
struct MaterialGraphSource {
    MaterialGraphSourceKind kind = MaterialGraphSourceKind::Gltf;
    org::materials::graph::library::GltfMaterialArguments gltf;
    org::materials::skyrim::SkyrimMaterialArguments skyrim;
    org::materials::graph::ProceduralGraph network;
    uint32_t shaderNode = 0;
    std::string document;
    std::string documentMaterial;
    bool twoSided = false; // the mesh draws both sides whatever the material says (OR-ed into the graph's)
    bool displacement = false; // Network: the network displaces by a height texture. The row holds its map and range; the program
                               // displaces when the row takes object Reyes (SupportsObjectReyesGeometricDisplacement), and
                               // without an atlas the material is the row's (GraphSourceRendersFromRow)
    std::shared_ptr<const MaterialDescription> row; // Network and Document: the importer's description (the material's identity);
                                                    // Skyrim: the full description the block was made from
    std::map<std::string, std::shared_ptr<TextureAsset>> textures;
    // Bind policy (D182, Materials_Overhaul_Plan.md §11.8.3.5): a material of a host's closed set binds its coalescing family's
    // maximal program, its absent optional textures neutral (CompileOptions::familyMaximal), unless the program-set archive
    // already holds its own program. So a preprocess that compiled the set's maximal programs leaves nothing to compile at bind.
    // Not part of the material's identity or program; not serialized (a runtime policy of the host that makes the material).
    bool bindFamilyMaximal = false;
};

// The description a row's fixed data and description coverage come from: a description material's program source, or a Skyrim
// source's row (MaterialGraphSource's comment); null for other graph sources.
inline const MaterialDescription* MaterialDescriptionRow(const std::shared_ptr<const MaterialDescription>& programSource,
    const std::shared_ptr<const MaterialGraphSource>& graphSource) {
    if (programSource) return programSource.get();
    return graphSource && graphSource->kind == MaterialGraphSourceKind::Skyrim ? graphSource->row.get() : nullptr;
}

struct TransparencyPick { bool isTransparent = false; bool masked = false; };

// Descriptor indices of the neutral textures a material binds for a texture that has no published image yet
// (MaterialManager owns them). A shader that samples that texture before its image arrives then reads a neutral value,
// never whatever resource happens to own descriptor 0. A streamed texture still resolves its published image through
// its streaming table row; the fallback is only its direct descriptor.
struct MaterialTextureFallbacks {
    static constexpr uint32_t kUnset = 0xffffffffu;
    uint32_t white = kUnset;      // (1, 1, 1, 1): the factor alone, as for a material without the texture
    uint32_t flatNormal = kUnset; // (0.5, 0.5, 1, 0.5): +Z for RGB, RG and alpha-green normal packings
    bool Valid() const { return white != kUnset && flatNormal != kUnset; }
};

inline bool HasMaterialTextureBinding(const TextureAndConstant& binding) {
    return binding.texture != nullptr || !binding.sourcePath.empty();
}

inline TransparencyPick PickTransparency(const MaterialDescription& d) {
    TransparencyPick t{};
    const bool hasOpacityTex = HasMaterialTextureBinding(d.opacity);
    const bool explicitBlend = (d.blendState == BlendState::BLEND_STATE_BLEND);
    const bool alphaFactor = (d.opacity.factor.Get() < 1.0f);

    t.isTransparent = hasOpacityTex || explicitBlend || alphaFactor || d.blendState == BlendState::BLEND_STATE_MASK;
    if (!t.isTransparent) return t;

    // Heuristic: prefer masked if alphaCutoff provided and we have an alpha-carrying tex
    const bool cutoff = (d.alphaCutoff > 0.0f);
    const bool hasAlphaCandidate = hasOpacityTex || HasMaterialTextureBinding(d.baseColor);
    t.masked = ((!explicitBlend) && cutoff && hasAlphaCandidate) || d.blendState == BlendState::BLEND_STATE_MASK;
    return t;
}

inline bool PickDescriptionDoubleSided(const MaterialDescription& d) {
    return d.forceDoubleSided ||
        d.opacity.factor.Get() < 1.0f;
}

inline bool HasMaterialHeightBinding(const MaterialDescription& d) {
    return d.heightMap.texture != nullptr || !d.heightMap.sourcePath.empty();
}

// BR_TEST_REYES_ANY_HEIGHT=1 (test only, docs/material/Materials_Cutover.md stages 3f and 4c): the USD importer takes a displaced
// material's own height map as its object Reyes atlas, in the map's UV set (USDGeometryConversion.cpp ResolveMaterialForMesh):
// the opt-in, AtlasBakedHeight and the atlas UV set name, the route SARP's and the NIF bake's atlas materials take, without the
// bake. Lets a synthetic scene (a USD material whose displacement is a texture) exercise object Reyes. BasicRenderer scenes are
// in metres: set objectReyesDisplacementScale to 1 (its default, 500, is for Skyrim units and throws a metre-sized panel out of
// view).
inline bool TestReyesAnyHeight() {
    static const bool on = [] {
        char* value = nullptr;
        size_t length = 0;
        const bool set = _dupenv_s(&value, &length, "BR_TEST_REYES_ANY_HEIGHT") == 0 && value != nullptr && value[0] == '1';
        free(value);
        return set;
    }();
    return on;
}

// The switch changes what an import resolves, and the CLod cache stores the resolved materials (a hit never opens the source).
// So it is part of the USD cache identities: otherwise a launch with the switch reuses an entry written without it, and the
// material has no atlas and does not displace.
inline const char* TestReyesAnyHeightIdentitySuffix() {
    return TestReyesAnyHeight() ? "#test_reyes_any_height=1" : "";
}

// The mesh has an object Reyes atlas: its height reads the atlas's UV set. The host may bind the atlas's texture later.
inline bool HasObjectReyesAtlasHeight(const MaterialDescription& d) {
    return d.objectSurfaceSamplingMode == ObjectSurfaceSamplingMode::AtlasBakedHeight &&
        d.heightMap.uvSetName == "__object_reyes_atlas_height";
}

// A displaced network whose mesh has no object Reyes atlas renders from its row's description, which draws the height as
// parallax; the network's program only displaces.
inline bool GraphSourceRendersFromRow(const MaterialGraphSource& source, const MaterialDescription& row) {
    return source.kind == MaterialGraphSourceKind::Network && source.displacement && !HasObjectReyesAtlasHeight(row);
}

inline bool SupportsObjectReyesGeometricDisplacement(const MaterialDescription& d) {
    return d.enableGeometricDisplacement &&
        d.geometricDisplacementOptIn &&
        HasObjectReyesAtlasHeight(d) &&
        HasMaterialHeightBinding(d) &&
        !d.heightMapFromBaseColorAlpha &&
        (d.heightMap.channels.empty() || d.heightMap.channels[0] == 0u);
}

// Object triplanar stochastic sampling: the runtime flag (MATERIAL_OBJECT_TRIPLANAR_STOCHASTIC) and the description graph's
// sampling node both come from here.
inline bool UsesObjectTriplanarStochastic(const MaterialDescription& d) {
    return d.objectSurfaceSamplingMode == ObjectSurfaceSamplingMode::TriplanarStochastic ||
        (d.objectSurfaceUseTriplanarProjection && d.objectSurfaceUseTripleTapStochastic);
}

// Model-space normal maps: the runtime flag (MATERIAL_OBJECT_SPACE_NORMAL_MAP) comes from here.
inline bool UsesObjectSpaceNormalMap(const MaterialDescription& d) {
    return d.normal.texture != nullptr && d.brniflyModelSpaceNormals;
}

// The technique a description renders with: passes, raster flags and compile flags. Defined in Material.cpp.
TechniqueDescriptor PickTechnique(const MaterialDescription& d);

class Material {
public:
    // An importer's material, tagged with the content family it came from (MaterialDescription::sourceFamily).
    static std::shared_ptr<Material> CreateShared(const MaterialDescription& desc, MaterialSourceFamily family) {
        MaterialDescription tagged = desc;
        tagged.sourceFamily = family;
        return CreateShared(tagged);
    }
    // Test switch (Materials_Cutover.md stage 4g): BR_TEST_GLINT_ALL=<density> gives every material a glint of that density, on
    // the fixed path and in programs alike, so content without glints checks the glint footprint. 0 when unset.
    static float TestForcedGlintDensity() {
        static const float forcedGlintDensity = [] {
            char* value = nullptr;
            size_t length = 0;
            float density = 0.0f;
            if (_dupenv_s(&value, &length, "BR_TEST_GLINT_ALL") == 0 && value != nullptr) density = std::strtof(value, nullptr);
            free(value);
            return density;
        }();
        return forcedGlintDensity;
    }
    static std::shared_ptr<Material> CreateShared(const MaterialDescription& desc) {
        if (const float forcedGlintDensity = TestForcedGlintDensity(); forcedGlintDensity > 0.0f && !desc.glintEnabled) {
            MaterialDescription forced = desc;
            forced.glintEnabled = true;
            forced.glint.density = forcedGlintDensity;
            return CreateShared(forced);
        }
        uint32_t materialFlags = 0;
        uint32_t psoFlags = 0;
        OpenPBRMaterialParameters canonicalOpenPBR = BuildCanonicalOpenPBRMaterial(desc);
        const auto transparency = PickTransparency(desc);
        materialFlags |= MaterialFlags::MATERIAL_PBR; // TODO: Non-PBR materials
        if (transparency.masked) {
            materialFlags |= MaterialFlags::MATERIAL_ALPHA_TEST;
        }
        if (desc.baseColor.texture) {
            materialFlags |= MaterialFlags::MATERIAL_BASE_COLOR_TEXTURE | MaterialFlags::MATERIAL_TEXTURED;
        }
        if (desc.metallic.texture) {
            materialFlags |= MaterialFlags::MATERIAL_PBR | MaterialFlags::MATERIAL_METALLIC_TEXTURE | MaterialFlags::MATERIAL_TEXTURED;
        }
        if (desc.roughness.texture) {
            materialFlags |= MaterialFlags::MATERIAL_PBR | MaterialFlags::MATERIAL_ROUGHNESS_TEXTURE | MaterialFlags::MATERIAL_TEXTURED;
        }
        if (desc.emissive.texture) {
            materialFlags |= MaterialFlags::MATERIAL_EMISSIVE_TEXTURE | MaterialFlags::MATERIAL_TEXTURED;
        }
        if (desc.normal.texture) {
            materialFlags |= MaterialFlags::MATERIAL_NORMAL_MAP | MaterialFlags::MATERIAL_TEXTURED;
            if (UsesObjectSpaceNormalMap(desc)) {
                materialFlags |= MaterialFlags::MATERIAL_OBJECT_SPACE_NORMAL_MAP;
            }
        }
        if (desc.heightMapFromBaseColorAlpha && desc.baseColor.texture) {
            materialFlags |= MaterialFlags::MATERIAL_PARALLAX | MaterialFlags::MATERIAL_TEXTURED | MaterialFlags::MATERIAL_HEIGHT_FROM_BASE_ALPHA;
        }
        if (HasMaterialHeightBinding(desc)) {
            materialFlags |= MaterialFlags::MATERIAL_PARALLAX | MaterialFlags::MATERIAL_TEXTURED;
        }
        if (SupportsObjectReyesGeometricDisplacement(desc)) {
            materialFlags |= MaterialFlags::MATERIAL_GEOMETRIC_DISPLACEMENT;
        }
        if (UsesObjectTriplanarStochastic(desc)) {
            materialFlags |= MaterialFlags::MATERIAL_OBJECT_TRIPLANAR_STOCHASTIC;
        }
        auto diffuseColor = desc.diffuseColor;
        auto emissiveColor = desc.emissiveColor;
        if (desc.opacity.texture) { // TODO: How can we tell if this should be used as a mask or as a blend?
            materialFlags |= MaterialFlags::MATERIAL_OPACITY_TEXTURE | MaterialFlags::MATERIAL_TEXTURED;
        }
        if (desc.opacity.factor.Get() < 1.0f) {
            materialFlags |= MaterialFlags::MATERIAL_DOUBLE_SIDED;
            diffuseColor.w = desc.opacity.factor.Get(); // Use opacity factor as alpha
        }
        if (desc.forceDoubleSided) {
            materialFlags |= MaterialFlags::MATERIAL_DOUBLE_SIDED;
        }
        if (desc.openPBRTextures.coatColor.texture ||
            desc.openPBRTextures.coatWeight.texture ||
            desc.openPBRTextures.coatRoughness.texture ||
            desc.openPBRTextures.fuzzColor.texture ||
            desc.openPBRTextures.fuzzWeight.texture ||
            desc.openPBRTextures.fuzzRoughness.texture) {
            materialFlags |= MaterialFlags::MATERIAL_TEXTURED;
        }
        if (desc.negateNormals) {
            materialFlags |= MaterialFlags::MATERIAL_NEGATE_NORMALS;
        }
        if (desc.invertNormalGreen) {
            materialFlags |= MaterialFlags::MATERIAL_INVERT_NORMAL_GREEN;
        }
        const float emissiveScalar = desc.emissive.factor.Get();
        emissiveColor.x *= emissiveScalar;
        emissiveColor.y *= emissiveScalar;
        emissiveColor.z *= emissiveScalar;
		TechniqueDescriptor technique = PickTechnique(desc);

        auto material = CreateShared(
            desc.name,
            static_cast<MaterialFlags>(materialFlags),
            static_cast<PSOFlags>(psoFlags),
            desc.baseColor.texture,
            desc.normal.texture,
            desc.aoMap.texture,
            desc.heightMapFromBaseColorAlpha && !desc.heightMap.texture ? desc.baseColor.texture : desc.heightMap.texture,
            desc.metallic.texture,
            desc.roughness.texture,
            desc.emissive.texture,
            desc.opacity.texture,
            desc.metallic.factor.Get(),
            desc.roughness.factor.Get(),
            diffuseColor,
            emissiveColor,
            desc.baseColor.channels,
            desc.normal.channels,
            desc.aoMap.channels,
            desc.heightMapFromBaseColorAlpha && !desc.heightMap.texture ? std::vector<uint32_t>{ 3u } : desc.heightMap.channels,
            desc.metallic.channels,
            desc.roughness.channels,
            desc.emissive.channels,
            desc.baseColor.uvSetIndex,
            desc.normal.uvSetIndex,
            desc.aoMap.uvSetIndex,
            desc.heightMapFromBaseColorAlpha && !desc.heightMap.texture ? desc.baseColor.uvSetIndex : desc.heightMap.uvSetIndex,
            desc.metallic.uvSetIndex,
            desc.roughness.uvSetIndex,
            desc.emissive.uvSetIndex,
            desc.opacity.uvSetIndex,
			desc.heightMapScale,
			desc.geometricDisplacementMin,
			desc.geometricDisplacementMax,
			desc.enableGeometricDisplacement,
            technique,
            canonicalOpenPBR,
            desc.openPBRTextures,
            desc.alphaCutoff,
            desc.brniflyVertexAlpha,
            desc.brniflyZBufferWrite,
            desc.brniflyDecal,
            desc.brniflyDynamicDecal,
            desc.brniflyModelSpaceNormals
        );
        material->m_materialModel = desc.materialModel;
        material->m_materialData.sourceMaterialId = {
            static_cast<std::uint32_t>(desc.sourceMaterialIdentity),
            static_cast<std::uint32_t>(desc.sourceMaterialIdentity >> 32u)
        };
        material->m_materialData.semanticFamily = desc.semanticFamily;
        material->m_materialData.surfaceFlags = desc.surfaceFlags;
        material->m_materialData.diagnosticReason = desc.diagnosticReason;
        material->m_diagnosticReason = desc.diagnosticReason;
        material->m_materialData.glintEnabled = desc.glintEnabled ? 1u : 0u;
        material->m_materialData.glintParameters = PackMaterialGlint(desc.glint);
        material->m_geometricDisplacementOptIn = desc.geometricDisplacementOptIn;
        material->m_materialData.objectSurfaceSamplingMode = static_cast<uint32_t>(desc.objectSurfaceSamplingMode);
        material->m_materialData.objectSurfaceTexelDensity = std::max(desc.objectSurfaceTexelDensity, 1.0e-6f);
        material->m_staticTextureOverrideSourceName = desc.staticTextureOverrideSourceName;
        material->SetUvTransform(desc.uvTransform);
        material->m_extensionKind = desc.extensionKind;
        material->SetLogicalTextureSourcePaths(desc);
        material->m_additionalTextures = desc.additionalTextures;
        material->m_skyrimTextures = desc.skyrimTextures;
        material->m_textureClampMode = desc.textureClampMode;
        material->m_skyrimShader = desc.skyrimShader;
        material->m_skyrimPbr = desc.skyrimPbr;
        material->RecordProgramSource(desc);
        return material;
    }
    // A material whose program is built from `source` (OP9.5, OP9.6). Its row is derived from the graph its program compiles
    // from (org::materials::graph::DeriveMaterialRowTraits): the alpha mode gives the technique (blend:
    // the OIT pass; mask: the alpha test) and MATERIAL_ALPHA_TEST, the graph's sides MATERIAL_DOUBLE_SIDED, its images the
    // texture streaming set (ForEachReferencedTexture). No fixed slots and no description coverage: until the program binds,
    // the coverage row tests nothing and no micromap answers for it. A glTF source's twoSided is set to BasicRenderer's rule
    // first (glTF doubleSided, or a base colour texture whose alpha is not all opaque), so the program and the row follow it.
    static std::shared_ptr<Material> CreateFromGraphSource(const MaterialGraphSource& source, MaterialSourceFamily family);
    // A Skyrim material (Materials_Overhaul_Plan.md §11.8, OP11.2b): `desc` as the Skyrim library's argument block (the surface
    // part and identity from the description, BasicRenderer's SkyrimArgumentsFromDescription; the shader part `shader`'s when
    // given), a MaterialGraphSourceKind::Skyrim source whose row is the description (MaterialGraphSource's comment). Its program
    // equals the description's (one orgm_openpbr_surface call, skyrim_default). What the block cannot state (terrain, a
    // registered closure kind, additional textures) is a description material, as CreateShared makes it (counted in
    // SkyrimCounts).
    // `bindFamilyMaximal` sets the source's bind policy (MaterialGraphSource::bindFamilyMaximal).
    static std::shared_ptr<Material> CreateSkyrimShared(const MaterialDescription& desc, MaterialSourceFamily family,
        const org::materials::skyrim::ShaderInputs* shader = nullptr, bool bindFamilyMaximal = false);
    // Counts for a host's report: Skyrim sources made, descriptions the block refused, and Skyrim sources whose program's row
    // traits (alpha mode, sides, displacement) give another technique than the description's (PickTechnique, which is kept: W267).
    struct SkyrimCreationCounts {
        uint64_t sources = 0;
        uint64_t descriptionFallbacks = 0;
        uint64_t techniqueDifferences = 0;
    };
    static SkyrimCreationCounts SkyrimCounts();
    ~Material();
    // Keeps the description for content programs and its content family (CreateShared from a description calls it).
    void RecordProgramSource(const MaterialDescription& desc);
    // The graph source of a material made by CreateFromGraphSource (its content program is built from it); null otherwise.
    std::shared_ptr<const MaterialGraphSource> GetGraphSource() const { return m_graphSource; }
    // A graph-sourced row's record flags (MaterialManager::CaptureMaterialData); nullopt for a description's (from its factors).
    std::optional<uint32_t> GraphRecordFlags() const { return m_graphRecordFlags; }

    void SetHeightmap(std::shared_ptr<TextureAsset> heightmap);
    void SetTextureScale(float scale);
    void SetHeightmapScale(float scale);
    void MergeReyesUvDensity(DirectX::XMFLOAT2 density);
    DirectX::XMFLOAT2 GetReyesUvDensity() const { return m_materialData.reyesUvDensity; }
    void SetTerrainSetIndex(uint32_t index, bool terrainParallaxCapable = false);
    void SetRasterBucketIndex(uint32_t index);
    // KHR_texture_transform for every texture slot. A non-identity transform drops the material's opacity micromaps:
    // the offline bake samples alpha by the untransformed mesh UV.
    void SetUvTransform(const MaterialUvTransform& transform);
    MaterialUvTransform const& GetUvTransform() const { return m_uvTransform; }
    // Sets the base colour (rgb; the factor's alpha stays) in the material's rows, the OpenPBR row's included. The technique,
    // compile-flags slot and raster bucket are left alone, so no pipeline is built (Slab_Implementation_Plan.md P1.7). Called on
    // the material acceptance domain: MaterialManager::EditMaterialBaseColor.
    void SetBaseColor(DirectX::XMFLOAT3 color);
    std::string const& GetName() const { return m_name; }
    PSOFlags GetPSOFlags() const { return m_psoFlags; }
    MaterialFlags GetMaterialFlags() const { return static_cast<MaterialFlags>(m_materialData.materialFlags); }
    static std::shared_ptr<Material> GetDefaultMaterial();
    TechniqueDescriptor const& Technique() const { return m_technique; }
    OpenPBRMaterialParameters const& GetOpenPBRMaterial() const { return m_openPBRMaterial; }
    OpenPBRTextureBindings const& GetOpenPBRTextures() const { return m_openPBRTextures; }
    std::vector<MaterialAdditionalTexture> const& GetAdditionalTextures() const { return m_additionalTextures; }
    // The Skyrim shader part the material was made with (MaterialDescription::skyrimShader); null: none known.
    const std::shared_ptr<const org::materials::skyrim::ShaderInputs>& SkyrimShader() const { return m_skyrimShader; }
    bool BrniflyVertexAlpha() const { return m_brniflyVertexAlpha; }
    bool BrniflyZBufferWrite() const { return m_brniflyZBufferWrite; }
    bool BrniflyDecal() const { return m_brniflyDecal; }
    bool BrniflyDynamicDecal() const { return m_brniflyDynamicDecal; }
    bool BrniflyModelSpaceNormals() const { return m_brniflyModelSpaceNormals; }
    MaterialDescription ToCacheDescription() const;
    void SetLogicalTextureSourcePaths(const MaterialDescription& desc);
    static void DestroyDefaultMaterial() {
        defaultMaterial.reset();
    }
    uint32_t GetMaterialID() const { return m_materialID; }
    uint32_t GetDiagnosticReason() const { return m_diagnosticReason; }
    MaterialData const& GetData() const { return m_materialData; }
    // The description the material was created from (RecordProgramSource), kept for content programs (docs/material/
    // Materials_Cutover.md stage 2); null for a material made another way. SetBaseColor keeps it current.
    std::shared_ptr<const MaterialDescription> GetProgramSource() const { return m_programSource; }
    bool IsObjectReyesAtlasHeightMaterial() const {
        return m_materialData.objectSurfaceSamplingMode == static_cast<uint32_t>(ObjectSurfaceSamplingMode::AtlasBakedHeight);
    }
    std::shared_ptr<TextureAsset> GetHeightMapTexture() const { return m_heightMap; }
    // The alpha test's textures, for the offline opacity micromap bake. Null when the material has none.
    std::shared_ptr<TextureAsset> GetBaseColorTexture() const { return m_baseColorTexture; }
    std::shared_ptr<TextureAsset> GetOpacityTexture() const { return m_opacityTexture; }
    // Rebuilds the material's descriptor tuple. A texture without a published image binds its fallback.
    void RefreshTextureBindings(org::runtime::IDescriptorService* descriptorService, const MaterialTextureFallbacks& fallbacks);
    void ForEachReferencedTexture(const std::function<void(const std::shared_ptr<TextureAsset>&)>& visitor) const;
private:
	// Starts at 1: material ID 0 means "no material" (MaterialManager::ReserveMaterialUsage rejects it).
	inline static std::atomic<uint32_t> globalMaterialCount{ 1 };
	const uint32_t m_materialID = globalMaterialCount.fetch_add(1, std::memory_order_relaxed);
    uint32_t m_diagnosticReason = 0;

    std::string m_name;
    std::shared_ptr<TextureAsset> m_baseColorTexture;
    std::shared_ptr<TextureAsset> m_normalTexture;
    std::shared_ptr<TextureAsset> m_aoMap;
    std::shared_ptr<TextureAsset> m_heightMap;
    std::shared_ptr<TextureAsset> m_roughnessTexture;
    std::shared_ptr<TextureAsset> m_metallicTexture;
    std::shared_ptr<TextureAsset> m_emissiveTexture;
    std::shared_ptr<TextureAsset> m_opacityTexture;
    std::string m_baseColorSourcePath;
    std::string m_normalSourcePath;
    std::string m_aoSourcePath;
    std::string m_heightSourcePath;
    std::string m_roughnessSourcePath;
    std::string m_metallicSourcePath;
    std::string m_emissiveSourcePath;
    std::string m_opacitySourcePath;
    std::vector<uint32_t> m_baseColorChannels;
    std::vector<uint32_t> m_normalChannels;
    std::vector<uint32_t> m_aoChannel;
    std::vector<uint32_t> m_heightChannel;
    std::vector<uint32_t> m_metallicChannel;
    std::vector<uint32_t> m_roughnessChannel;
    std::vector<uint32_t> m_emissiveChannels;
    uint32_t m_baseColorUvSetIndex = 0;
    uint32_t m_normalUvSetIndex = 0;
    uint32_t m_aoUvSetIndex = 0;
    uint32_t m_heightUvSetIndex = 0;
    uint32_t m_metallicUvSetIndex = 0;
    uint32_t m_roughnessUvSetIndex = 0;
    uint32_t m_emissiveUvSetIndex = 0;
    uint32_t m_opacityUvSetIndex = 0;
    float m_metallicFactor;
    float m_roughnessFactor;
    DirectX::XMFLOAT4 m_baseColorFactor;
    DirectX::XMFLOAT4 m_emissiveFactor;
    MaterialData m_materialData = {};
    PSOFlags m_psoFlags;
    TechniqueDescriptor m_technique;
    MaterialModel m_materialModel = MaterialModel::LegacyPreviewSurface;
    MaterialSourceFamily m_sourceFamily = MaterialSourceFamily::Unknown;
    std::shared_ptr<const MaterialDescription> m_programSource;
    std::shared_ptr<const MaterialGraphSource> m_graphSource; // CreateFromGraphSource; m_programSource is then null
    std::optional<uint32_t> m_graphRecordFlags;               // CreateFromGraphSource
    OpenPBRMaterialParameters m_openPBRMaterial = {};
    OpenPBRTextureBindings m_openPBRTextures = {};
    std::vector<MaterialAdditionalTexture> m_additionalTextures;
    SkyrimTextureBindings m_skyrimTextures; // the description's Skyrim slots (OP11.4b), for ToCacheDescription
    std::uint8_t m_textureClampMode = 3; // MaterialDescription::textureClampMode, for ToCacheDescription
    std::shared_ptr<const org::materials::skyrim::ShaderInputs> m_skyrimShader;
    std::shared_ptr<const org::materials::skyrim::CommunityShadersPbrInputs> m_skyrimPbr; // MaterialDescription::skyrimPbr
    bool m_brniflyVertexAlpha = false;
    bool m_brniflyZBufferWrite = true;
    bool m_brniflyDecal = false;
    bool m_brniflyDynamicDecal = false;
    bool m_brniflyModelSpaceNormals = false;
    bool m_geometricDisplacementOptIn = false;
    std::string m_staticTextureOverrideSourceName;
    MaterialUvTransform m_uvTransform = {};
    MaterialExtensionKind m_extensionKind = {}; // the base's registered closure kind (P5b.5), kept for the description
    Material(const std::string& name,
        MaterialFlags materialFlags, PSOFlags psoFlags);

    Material(const std::string& name,
        MaterialFlags materialFlags, PSOFlags psoFlags,
        std::shared_ptr<TextureAsset> baseColorTexture,
        std::shared_ptr<TextureAsset> normalTexture,
        std::shared_ptr<TextureAsset> aoMap,
        std::shared_ptr<TextureAsset> heightMap,
        std::shared_ptr<TextureAsset> metallicTexture,
        std::shared_ptr<TextureAsset> m_roughnessTexture,
        std::shared_ptr<TextureAsset> emissiveTexture,
        std::shared_ptr<TextureAsset> opacityTexture,
        float metallicFactor,
        float roughnessFactor,
        DirectX::XMFLOAT4 baseColorFactor,
        DirectX::XMFLOAT4 emissiveFactor,
        std::vector<uint32_t> baseColorChannels,
        std::vector<uint32_t> normalChannels,
        std::vector<uint32_t> aoChannel,
        std::vector<uint32_t> heightChannel,
        std::vector<uint32_t> metallicChannel,
        std::vector<uint32_t> roughnessChannel,
        std::vector<uint32_t> emissiveChannels,
        uint32_t baseColorUvSetIndex,
        uint32_t normalUvSetIndex,
        uint32_t aoUvSetIndex,
        uint32_t heightUvSetIndex,
        uint32_t metallicUvSetIndex,
        uint32_t roughnessUvSetIndex,
        uint32_t emissiveUvSetIndex,
        uint32_t opacityUvSetIndex,
		float heightMapScale,
		float geometricDisplacementMin,
		float geometricDisplacementMax,
		bool geometricDisplacementEnabled,
        TechniqueDescriptor technique,
        OpenPBRMaterialParameters openPBRMaterial,
        OpenPBRTextureBindings openPBRTextures,
        float alphaCutoff,
        bool brniflyVertexAlpha,
        bool brniflyZBufferWrite,
        bool brniflyDecal,
        bool brniflyDynamicDecal,
        bool brniflyModelSpaceNormals);

    static std::shared_ptr<Material> CreateShared(const std::string& name,
        MaterialFlags materialFlags, PSOFlags psoFlags,
        std::shared_ptr<TextureAsset> baseColorTexture,
        std::shared_ptr<TextureAsset> normalTexture,
        std::shared_ptr<TextureAsset> aoMap,
        std::shared_ptr<TextureAsset> heightMap,
        std::shared_ptr<TextureAsset> metallicTexture,
        std::shared_ptr<TextureAsset> roughnessTexture,
        std::shared_ptr<TextureAsset> emissiveTexture,
        std::shared_ptr<TextureAsset> opacityTexture,
        float metallicFactor,
        float roughnessFactor,
        DirectX::XMFLOAT4 baseColorFactor,
        DirectX::XMFLOAT4 emissiveFactor,
        std::vector<uint32_t> baseColorChannels,
        std::vector<uint32_t> normalChannels,
        std::vector<uint32_t> aoChannel,
        std::vector<uint32_t> heightChannel,
        std::vector<uint32_t> metallicChannel,
        std::vector<uint32_t> roughnessChannel,
        std::vector<uint32_t> emissiveChannels,
        uint32_t baseColorUvSetIndex,
        uint32_t normalUvSetIndex,
        uint32_t aoUvSetIndex,
        uint32_t heightUvSetIndex,
        uint32_t metallicUvSetIndex,
        uint32_t roughnessUvSetIndex,
        uint32_t emissiveUvSetIndex,
        uint32_t opacityUvSetIndex,
		float heightMapScale,
		float geometricDisplacementMin,
		float geometricDisplacementMax,
		bool geometricDisplacementEnabled,
        TechniqueDescriptor technique,
        OpenPBRMaterialParameters openPBRMaterial,
        OpenPBRTextureBindings openPBRTextures,
        float alphaCutoff,
        bool brniflyVertexAlpha,
        bool brniflyZBufferWrite,
        bool brniflyDecal,
        bool brniflyDynamicDecal,
        bool brniflyModelSpaceNormals) {
        return std::shared_ptr<Material>(new Material(name, materialFlags, psoFlags,
            baseColorTexture, normalTexture, aoMap, heightMap,
            metallicTexture, roughnessTexture, emissiveTexture, opacityTexture,
            metallicFactor, roughnessFactor, baseColorFactor, emissiveFactor,
            baseColorChannels, normalChannels, aoChannel, heightChannel,
            metallicChannel, roughnessChannel, emissiveChannels,
            baseColorUvSetIndex, normalUvSetIndex, aoUvSetIndex, heightUvSetIndex,
			metallicUvSetIndex, roughnessUvSetIndex, emissiveUvSetIndex, opacityUvSetIndex,
			heightMapScale, geometricDisplacementMin, geometricDisplacementMax, geometricDisplacementEnabled,
            technique,
            openPBRMaterial,
            openPBRTextures,
            alphaCutoff,
            brniflyVertexAlpha,
            brniflyZBufferWrite,
            brniflyDecal,
            brniflyDynamicDecal,
            brniflyModelSpaceNormals));
    }

    inline static std::shared_ptr<Material> defaultMaterial;
};
