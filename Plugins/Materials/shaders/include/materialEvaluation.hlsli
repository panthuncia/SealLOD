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
// A host whose pixels are not MaterialInputs (BasicRenderer's terrain, Materials_Cutover.md C5) writes the surface itself. It
// defines MATERIALS_HOST_SURFACE_WRITE as the path of a file the module includes after its surface writer, which implements
//   void MaterialsHostWriteSurface(uint2 pixel, MaterialsHostPixelSample sample)
// with the module's write functions. Its sample type then needs no materialInputs.
//
// Why the host resolves and evaluates in one call, not MaterialsHostLoadPixelGeometry: the material steers the geometry fetch
// (whether world derivatives are needed, how a displaced patch is fetched and shaded), so the fetch cannot finish before the
// material is known.

#include "MaterialsHost/materials_evaluation.hlsli"
#include "MaterialsShaders/include/materialSurfaceWrite.hlsli"
#if defined(MATERIALS_HOST_SURFACE_WRITE)
#include MATERIALS_HOST_SURFACE_WRITE
#endif

void MaterialEvaluatePixel(uint2 pixel, uint64_t visibility)
{
    MaterialsHostPixelSample sample;
    if (!MaterialsHostResolvePixel(pixel, visibility, sample))
    {
        return;
    }
#if defined(MATERIALS_HOST_SURFACE_WRITE)
    MaterialsHostWriteSurface(pixel, sample);
#else
    MaterialWriteSurfaceSample(pixel, sample.motionVector, sample.materialInputs);
#endif
    MaterialsHostFinishPixel(pixel, visibility, sample);
}

#endif // MATERIALS_MATERIAL_EVALUATION_HLSLI
