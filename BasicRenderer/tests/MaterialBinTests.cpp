#include <iostream>
#include <stdexcept>

#include <BasicRenderer/Pipeline/DrawWorkload.h>
#include <BasicRenderer/Pipeline/MaterialBinKeys.h>
#include <BasicRenderer/Pipeline/RasterBucketFlags.h>
#include <ORGClusterLOD/Runtime/CLodRasterBucketTraits.h>
#include "Integrations/CLod/BrCLodRasterBuckets.h"
#include "Integrations/Materials/Evaluation/MaterialBinRegistry.h"

// The material evaluation bins and the keys around them (docs/material/Materials_Cutover.md stage 14f): the bin registry's
// host slots and program slots, the gate variant keys, the draw workload key's blend bits, and the raster bucket traits CLod reads.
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

void TestHostBins()
{
    using namespace br::render;
    MaterialBinRegistry registry;
    Require(registry.GetSlotsUsed() == kMaterialFirstProgramBin, "the host bins are counted before any acquisition");
    Require(registry.GetActiveKeys().empty(), "no bin is active before an acquisition");
    Require(kMaterialBinNone < kMaterialFirstProgramBin && kMaterialBinVoxelFallback < kMaterialFirstProgramBin &&
        kMaterialBinReyesFallback < kMaterialFirstProgramBin, "the host bins lie below the program bins");
    // Every acquired bin is a program's (terrain's too since OP7.2): the first takes the first program slot.
    Require(registry.Acquire(ProgramKey(0u)).slot == kMaterialFirstProgramBin, "the first bin acquired is a program slot");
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

// A program's gate variant bins (D193 (b)): no closed gate is the program's own bin; closed gates set the variant flag and the
// gate field, which every gate bit fits (kMaxRuntimeGates); the shader key drops both, and every other bit survives.
void TestGateBinKeys()
{
    using namespace br::render;
    const MaterialBinKey program = ProgramKey(42u, kMaterialProgramReyesPatchGeometry);
    Require(MaterialProgramGateBinKey(program, 0u) == program, "no closed gate is the program's own bin");
    for (std::uint32_t gate = 0; gate < org::materials::graph::kMaxRuntimeGates; ++gate) {
        const std::uint32_t closed = 1u << gate;
        const MaterialBinKey key = MaterialProgramGateBinKey(program, closed);
        Require((key & kMaterialProgramGateVariant) != 0u, "a closed gate sets the variant flag");
        Require(((key & kMaterialProgramGateMask) >> kMaterialProgramGateShift) == closed, "each gate bit round trips");
        Require(MaterialProgramShaderKey(key) == program, "the shader key drops the gate bits");
        Require(IsMaterialProgramBinKey(key), "a gate variant is a program bin");
    }
    const std::uint32_t all = (1u << org::materials::graph::kMaxRuntimeGates) - 1u;
    const MaterialBinKey every = MaterialProgramGateBinKey(program, all);
    Require(((every & kMaterialProgramGateMask) >> kMaterialProgramGateShift) == all, "every gate closed round trips");
    Require((every & 0xFFFFFFFFull) == 42u, "the program index survives the gate bits");
    Require(MaterialProgramGateBinKey(program, 0x5u) != MaterialProgramGateBinKey(program, 0x6u), "different closed sets are different bins");
    Require(MaterialProgramGateBinKey(program, 1u << org::materials::graph::kMaxRuntimeGates) == (program | kMaterialProgramGateVariant),
            "a gate bit past kMaxRuntimeGates is not kept");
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
    Require(BrCLodRasterBucketTraits(MaterialRasterFlagsNone) == org::clod::CLodRasterBucketTraitNoTransparentSurface,
        "a material's own bucket has no traits but its missing transparent surface");
    const MaterialRasterFlags all = MaterialRasterFlagsAlphaTest | MaterialRasterFlagsDoubleSided |
        MaterialRasterFlagsGeometricDisplacement | MaterialRasterFlagsSkinned;
    Require(BrCLodRasterBucketTraits(all) == (org::clod::CLodRasterBucketTraitAlphaTest | org::clod::CLodRasterBucketTraitDoubleSided |
        org::clod::CLodRasterBucketTraitDisplaced | org::clod::CLodRasterBucketTraitSkinned | org::clod::CLodRasterBucketTraitNoTransparentSurface),
        "each raster flag maps to its trait");
    const MaterialRasterFlags forward = WithForwardProgram(MaterialRasterFlagsDoubleSided, 3u);
    Require(BrCLodRasterBucketTraits(forward) == (org::clod::CLodRasterBucketTraitDoubleSided | org::clod::CLodRasterBucketTraitShadingVariant),
        "a blended program's forward bucket shades in the transparent rasters");
}
}

int main()
{
    try {
        TestHostBins();
        TestProgramBins();
        TestGateBinKeys();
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
