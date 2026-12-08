#include <iostream>
#include <stdexcept>

#include <BasicRenderer/Scene/VertexFlags.h>
#include "BasicRenderer/Pipeline/MeshDrawWorkload.h"
#include <CLod/Runtime/CLodRasterBucketTraits.h>
#include "Integrations/CLod/BrCLodRasterBuckets.h"
#include <BasicRenderer/Pipeline/RasterBucketFlags.h>
#include "Integrations/Materials/Evaluation/MaterialCompileFlagsSlotRegistry.h"

namespace {
void Require(bool condition, const char* message)
{
    if (!condition) {
        throw std::runtime_error(message);
    }
}

bool HasFlag(MaterialCompileFlags flags, MaterialCompileFlags flag)
{
    return (static_cast<uint64_t>(flags) & static_cast<uint64_t>(flag)) != 0u;
}

PerMaterialCB DisplacedMaterialData(float minHeight = 0.0f, float maxHeight = 1.0f)
{
    PerMaterialCB data{};
    data.geometricDisplacementEnabled = 1u;
    data.geometricDisplacementMin = minHeight;
    data.geometricDisplacementMax = maxHeight;
    return data;
}

void TestVariantComposition()
{
    const PerMaterialCB ordinary{};
    auto variants = ComposeMaterialEvalVariantSet(MaterialCompileNone, 0u, true, ordinary);
    Require(!variants.hasDistinctReyes && variants.reyes == variants.regular,
        "ordinary CLod material must alias Reyes to its regular variant");

    variants = ComposeMaterialEvalVariantSet(
        MaterialCompileBaseColorTexture,
        VertexFlags::VERTEX_SKINNED,
        true,
        ordinary);
    Require(HasFlag(variants.regular, MaterialCompileClodSkinning),
        "skinned material must use the skinned evaluation variant");
    Require(!variants.hasDistinctReyes && variants.reyes == variants.regular,
        "ordinary skinned material must not create a Reyes variant");

    const auto displaced = DisplacedMaterialData();
    variants = ComposeMaterialEvalVariantSet(
        MaterialCompileGeometricDisplacement,
        0u,
        true,
        displaced);
    Require(variants.hasDistinctReyes && HasFlag(variants.reyes, MaterialCompileClodReyesPatch),
        "displaced CLod material must create a distinct Reyes variant");

    variants = ComposeMaterialEvalVariantSet(
        MaterialCompileGeometricDisplacement,
        VertexFlags::VERTEX_SKINNED,
        true,
        displaced);
    Require(variants.hasDistinctReyes &&
        HasFlag(variants.regular, MaterialCompileClodSkinning) &&
        HasFlag(variants.reyes, MaterialCompileClodSkinning),
        "displaced skinned material must preserve skinning in both variants");

    variants = ComposeMaterialEvalVariantSet(
        MaterialCompileGeometricDisplacement,
        0u,
        false,
        displaced);
    Require(!variants.hasDistinctReyes, "non-CLod mesh must not create a Reyes variant");

    variants = ComposeMaterialEvalVariantSet(
        MaterialCompileGeometricDisplacement,
        0u,
        true,
        DisplacedMaterialData(1.0f, 1.0f));
    Require(!variants.hasDistinctReyes, "zero-range displacement must not create a Reyes variant");

    variants = ComposeMaterialEvalVariantSet(
        static_cast<MaterialCompileFlags>(
            MaterialCompileGeometricDisplacement | MaterialCompileHeightFromBaseAlpha),
        0u,
        true,
        displaced);
    Require(!variants.hasDistinctReyes,
        "base-alpha displacement must remain on the non-Reyes material path");

    variants = ComposeMaterialEvalVariantSet(
        MaterialCompileTerrain,
        0u,
        true,
        displaced);
    Require(variants.hasDistinctReyes, "displaced terrain must create a Reyes variant");
}

void TestGeometryMaterialSplit()
{
    // Every flag value splits into a geometry variant and material features that compose back to it, so PSO keys and
    // compile-flag slots built from the combined value are unchanged by the split.
    for (unsigned bit = 0; bit < 30u; ++bit) {
        const auto flag = static_cast<MaterialCompileFlags>(1ull << bit);
        const auto geometry = GetMaterialCompileGeometryVariant(flag);
        const auto material = GetMaterialCompileMaterialFeatures(flag);
        Require((geometry == MaterialCompileNone) != (material == MaterialCompileNone),
            "every compile flag must belong to exactly one of geometry variant and material features");
        Require(ComposeMaterialCompileFlags(material, geometry) == flag, "the split must compose back to the flag");
    }
    const auto combined = static_cast<MaterialCompileFlags>(
        MaterialCompileAlphaTest | MaterialCompileTerrain | MaterialCompileClodSkinning | MaterialCompileClodReyesPatch);
    Require(GetMaterialCompileGeometryVariant(combined) ==
            static_cast<MaterialCompileFlags>(MaterialCompileClodSkinning | MaterialCompileClodReyesPatch),
        "skinning and Reyes patches are geometry variant bits");
    Require(GetMaterialCompileMaterialFeatures(combined) ==
            static_cast<MaterialCompileFlags>(MaterialCompileAlphaTest | MaterialCompileTerrain),
        "alpha test and terrain are material features");
    Require(GetMaterialGeometryVariantFromVertexFlags(VertexFlags::VERTEX_SKINNED) == MaterialCompileClodSkinning &&
            GetMaterialGeometryVariantFromVertexFlags(0u) == MaterialCompileNone,
        "skinned vertices select the skinning geometry variant");
}

void TestSlotLifecycle()
{
    MaterialCompileFlagsSlotRegistry registry;
    const auto voxel = registry.Acquire(MaterialCompileVoxel);
    Require(voxel.slot != 0u && registry.GetUsageCount(MaterialCompileVoxel) == 1u,
        "voxel slot must be pinned by an acquisition");

    const auto first = registry.Acquire(MaterialCompileClodSkinning);
    const auto shared = registry.Acquire(MaterialCompileClodSkinning, 2u);
    Require(first.slot == shared.slot, "shared variant acquisitions must reuse the same slot");
    Require(registry.GetUsageCount(MaterialCompileClodSkinning) == 3u,
        "shared variant acquisitions must accumulate references");
    Require(registry.GetActiveFlags().size() == 2u,
        "only voxel and the shared variant should be active");

    Require(registry.Release(MaterialCompileClodSkinning, 2u),
        "partial release must succeed");
    Require(registry.GetUsageCount(MaterialCompileClodSkinning) == 1u,
        "partial release must retain the variant");
    Require(registry.Release(MaterialCompileClodSkinning),
        "final release must succeed");

    unsigned int releasedSlot = 0u;
    Require(registry.TryGet(MaterialCompileClodSkinning, releasedSlot) && releasedSlot == first.slot,
        "final release must preserve the interned GPU-visible variant mapping");
    Require(registry.GetUsageCount(MaterialCompileClodSkinning) == 0u,
        "final release must drop the CPU ownership count");
    Require(!registry.Release(MaterialCompileClodSkinning),
        "over-release must be rejected");

    const auto reacquired = registry.Acquire(MaterialCompileClodSkinning);
    Require(reacquired.slot == first.slot,
        "reacquiring a released variant must retain its lifetime-stable slot");
    const auto distinct = registry.Acquire(MaterialCompileNormalMap);
    Require(distinct.slot != first.slot, "an interned slot must never be reused for different flags");
    Require(registry.GetUsageCount(MaterialCompileVoxel) == 1u,
        "new variants must not disturb the pinned voxel variant");
}

// CLod reads raster buckets only through the host's traits; BR's must name the same PSO state its raster flags did.
void TestRasterBucketTraits()
{
    Require(br::render::BrCLodRasterBucketTraits(MaterialRasterFlagsNone) == CLodRasterBucketTraitNone,
        "an opaque single-sided bucket has no traits");
    const MaterialRasterFlags all = MaterialRasterFlagsAlphaTest | MaterialRasterFlagsDoubleSided |
        MaterialRasterFlagsGeometricDisplacement | MaterialRasterFlagsSkinned;
    Require(br::render::BrCLodRasterBucketTraits(all) == (CLodRasterBucketTraitAlphaTest | CLodRasterBucketTraitDoubleSided |
        CLodRasterBucketTraitDisplaced | CLodRasterBucketTraitSkinned), "each raster flag maps to its trait");
    Require(br::render::BrCLodRasterBucketTraits(MaterialRasterFlagsDoubleSided) == CLodRasterBucketTraitDoubleSided,
        "double-sided buckets disable culling and nothing else");
    const MaterialRasterFlags forwardOnly = WithForwardGlint(WithForwardUvSetCount(MaterialRasterFlagsNone, 2u), true);
    Require(br::render::BrCLodRasterBucketTraits(forwardOnly) == CLodRasterBucketTraitNone,
        "forward shading bits choose defines only, not traits");
}
}

// The slab template (docs/material P3.2) is a 3-bit field in the evaluation shader key: it survives the key, is a material
// feature rather than a geometry variant, and setting it replaces the previous value.
void TestSlabTemplateField()
{
    const MaterialCompileFlags base = static_cast<MaterialCompileFlags>(MaterialCompileNormalMap | MaterialCompileObjectSpaceNormalMap);
    for (uint32_t id = 0; id < 8; ++id) {
        const MaterialCompileFlags flags = WithMaterialSlabTemplate(base, id);
        Require(GetMaterialSlabTemplate(flags) == id, "the slab template must round-trip");
        Require(GetMaterialSlabTemplate(GetMaterialEvaluationShaderKey(flags)) == id, "the shader key must keep the slab template");
        Require(GetMaterialCompileGeometryVariant(flags) == MaterialCompileNone, "the slab template is not a geometry variant");
        Require((static_cast<uint64_t>(flags) & ~static_cast<uint64_t>(MaterialCompileSlabTemplateMask)) == static_cast<uint64_t>(base),
            "the slab template must not touch other flags");
    }
    Require(GetMaterialSlabTemplate(WithMaterialSlabTemplate(WithMaterialSlabTemplate(base, 5u), 1u)) == 1u,
        "setting the slab template must replace the old one");
}

int main()
{
    try {
        TestVariantComposition();
        TestGeometryMaterialSplit();
        TestSlotLifecycle();
        TestRasterBucketTraits();
        TestSlabTemplateField();
        std::cout << "MaterialEvalVariantTests passed\n";
        return 0;
    }
    catch (const std::exception& error) {
        std::cerr << "MaterialEvalVariantTests failed: " << error.what() << '\n';
        return 1;
    }
}
