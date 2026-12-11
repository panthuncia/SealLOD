#include <iostream>
#include <stdexcept>

#include <BasicRenderer/Pipeline/DrawWorkload.h>
#include <BasicRenderer/Pipeline/MaterialBinKeys.h>
#include <BasicRenderer/Pipeline/RasterBucketFlags.h>
#include <CLod/Runtime/CLodRasterBucketTraits.h>
#include "Integrations/CLod/BrCLodRasterBuckets.h"
#include "Integrations/Materials/Evaluation/MaterialBinRegistry.h"

// The material evaluation bins and the keys around them (docs/material/Materials_Cutover.md stage 14f): the bin registry's
// fixed terrain slots and program slots, the draw workload key's blend bits, and the raster bucket traits CLod reads.
namespace {
void Require(bool condition, const char* message)
{
    if (!condition) {
        throw std::runtime_error(message);
    }
}

br::render::MaterialBinKey ProgramKey(std::uint32_t index, br::render::MaterialBinKey geometry = 0u)
{
    return br::render::kMaterialProgramBinFlag | geometry | index;
}

void TestTerrainBins()
{
    using namespace br::render;
    MaterialBinRegistry registry;
    Require(registry.GetSlotsUsed() == kMaterialFirstProgramBin, "the host bins are counted before any acquisition");
    Require(registry.GetActiveKeys().empty(), "no bin is active before an acquisition");

    const auto terrain = registry.Acquire(kMaterialTerrainKey);
    const auto reyes = registry.Acquire(kMaterialTerrainReyesKey);
    Require(terrain.slot == kMaterialBinTerrain && reyes.slot == kMaterialBinTerrainReyes, "terrain's bins have fixed slots");
    Require(registry.GetSlotsUsed() == kMaterialFirstProgramBin, "terrain's bins take no program slot");
    Require(registry.GetActiveKeys().size() == 2u, "both terrain bins are active from their first acquisition");
    Require(registry.Acquire(kMaterialTerrainKey).slot == kMaterialBinTerrain, "a terrain key keeps its slot");
    Require(!registry.Reclaim(kMaterialTerrainKey), "terrain's bins are never reclaimed");
    Require(IsMaterialTerrainBinKey(kMaterialTerrainReyesKey) && !IsMaterialProgramBinKey(kMaterialTerrainReyesKey),
        "terrain keys are not program keys");
    for (const MaterialBinKey key : kMaterialTerrainEvaluationKeys) {
        Require(IsMaterialTerrainBinKey(key) && (key & kMaterialEvalTerrainRvtTelemetry) == 0u,
            "the warmed terrain list holds terrain keys with their debug options off");
    }
}

void TestProgramBins()
{
    using namespace br::render;
    MaterialBinRegistry registry;
    const auto first = registry.Acquire(ProgramKey(0u));
    const auto reyes = registry.Acquire(ProgramKey(0u, kMaterialProgramReyesPatchGeometry));
    Require(first.slot == kMaterialFirstProgramBin && first.createdSlot, "the first program bin takes the first program slot");
    Require(reyes.slot == kMaterialFirstProgramBin + 1u, "a program's geometry variant is a bin of its own");
    Require(registry.Acquire(ProgramKey(0u), 2u).slot == first.slot, "acquiring a program bin again reuses its slot");
    Require(registry.GetUsageCount(ProgramKey(0u)) == 3u, "acquisitions accumulate references");

    Require(!registry.Reclaim(ProgramKey(0u)), "a referenced program bin is not reclaimed");
    Require(registry.Release(ProgramKey(0u), 3u), "releasing every reference succeeds");
    Require(!registry.Release(ProgramKey(0u)), "over-release is rejected");
    unsigned int slot = 0u;
    Require(registry.TryGet(ProgramKey(0u), slot) && slot == first.slot, "a released program bin stays mapped until reclaimed");
    Require(registry.Reclaim(ProgramKey(0u)), "an unreferenced program bin is reclaimed");
    Require(!registry.TryGet(ProgramKey(0u), slot), "a reclaimed program bin is unmapped");
    Require(registry.GetActiveKeys().size() == 1u, "a reclaimed program bin is no longer active");
    Require(registry.Acquire(ProgramKey(7u)).slot == first.slot, "the next program bin takes the reclaimed slot");
    Require(registry.GetSlotsUsed() == kMaterialFirstProgramBin + 2u, "reusing a slot does not grow the bins");
}

void TestDrawWorkloadKey()
{
    DrawWorkloadKey key{};
    for (std::uint32_t bits = 0u; bits < 4u; ++bits) {
        key.SetBlendBits(bits);
        Require(key.BlendBits() == bits, "blend bits round trip");
    }
    DrawWorkloadKey blend{ .alphaBlend = true };
    DrawWorkloadKey test{ .alphaTest = true };
    Require(!(blend == test), "blend and alpha test key different workloads");
    Require(DrawWorkloadKey::Hasher{}(blend) == DrawWorkloadKey::Hasher{}(DrawWorkloadKey{ .alphaBlend = true }),
        "equal keys hash alike");
}

// CLod reads raster buckets only through the host's traits; BR's must name the same PSO state its raster flags did.
void TestRasterBucketTraits()
{
    using br::render::BrCLodRasterBucketTraits;
    Require(BrCLodRasterBucketTraits(MaterialRasterFlagsNone) == CLodRasterBucketTraitNoTransparentSurface,
        "a material's own bucket has no traits but its missing transparent surface");
    const MaterialRasterFlags all = MaterialRasterFlagsAlphaTest | MaterialRasterFlagsDoubleSided |
        MaterialRasterFlagsGeometricDisplacement | MaterialRasterFlagsSkinned;
    Require(BrCLodRasterBucketTraits(all) == (CLodRasterBucketTraitAlphaTest | CLodRasterBucketTraitDoubleSided |
        CLodRasterBucketTraitDisplaced | CLodRasterBucketTraitSkinned | CLodRasterBucketTraitNoTransparentSurface),
        "each raster flag maps to its trait");
    const MaterialRasterFlags forward = WithForwardProgram(MaterialRasterFlagsDoubleSided, 3u);
    Require(BrCLodRasterBucketTraits(forward) == (CLodRasterBucketTraitDoubleSided | CLodRasterBucketTraitShadingVariant),
        "a blended program's forward bucket shades in the transparent rasters");
}
}

int main()
{
    try {
        TestTerrainBins();
        TestProgramBins();
        TestDrawWorkloadKey();
        TestRasterBucketTraits();
        std::cout << "MaterialBinTests passed\n";
        return 0;
    }
    catch (const std::exception& error) {
        std::cerr << "MaterialBinTests failed: " << error.what() << '\n';
        return 1;
    }
}
