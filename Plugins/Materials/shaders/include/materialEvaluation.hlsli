#ifndef MATERIALS_MATERIAL_EVALUATION_HLSLI
#define MATERIALS_MATERIAL_EVALUATION_HLSLI

// A pixel's material evaluation (Materials_Module_Plan.md stage 8): the host resolves the pixel's geometry and evaluates its
// material on it (materials.geometry.v1: the module's MaterialEvaluateAtGeometry on the host's MaterialGeometrySample), the
// module writes the surface (materialSurfaceWrite.hlsli), and the host adds its own views of the pixel.
//
// The host implements (MaterialsHost/materials_evaluation.hlsli), included first so its configuration precedes the module's
// headers:
//   MaterialsHostPixelSample                a type with members `float2 motionVector` and `MaterialInputs materialInputs`
//   bool MaterialsHostResolvePixel(uint2 pixel, uint64_t visibility, out MaterialsHostPixelSample sample)
//                                           the pixel's evaluated material and motion; false: nothing to write
//   void MaterialsHostFinishPixel(uint2 pixel, uint64_t visibility, MaterialsHostPixelSample sample)
//                                           after the surface write (the host's debug views)
//
// Why the host resolves and evaluates in one call, not MaterialsHostLoadPixelGeometry: the material steers the geometry fetch
// (whether world derivatives are needed, how a displaced patch is fetched and shaded), so the fetch cannot finish before the
// material is known.

#include "MaterialsHost/materials_evaluation.hlsli"
#include "MaterialsShaders/include/materialSurfaceWrite.hlsli"

void MaterialEvaluatePixel(uint2 pixel, uint64_t visibility)
{
    MaterialsHostPixelSample sample;
    if (!MaterialsHostResolvePixel(pixel, visibility, sample))
    {
        return;
    }
    MaterialWriteSurfaceSample(pixel, sample.motionVector, sample.materialInputs);
    MaterialsHostFinishPixel(pixel, visibility, sample);
}

#endif // MATERIALS_MATERIAL_EVALUATION_HLSLI
