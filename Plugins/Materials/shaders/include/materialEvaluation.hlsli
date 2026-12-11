#ifndef MATERIALS_MATERIAL_EVALUATION_HLSLI
#define MATERIALS_MATERIAL_EVALUATION_HLSLI

// A pixel's evaluation by a surface the host evaluates and writes itself (Materials_Module_Plan.md stage 8): the host resolves the
// pixel and its surface, writes it with the module's pieces (materialHostSurfaceWrite.hlsli), and adds its own views of the pixel.
// BasicRenderer's terrain is the one such surface (Materials_Cutover.md C5). Every other material evaluates through its compiled
// program (materialProgramEvaluation.hlsli); the transitional writer from a material's OpenPBR inputs is gone (stage 14d).
//
// The host implements (MaterialsHost/materials_evaluation.hlsli), included first so its configuration precedes the module's
// headers:
//   MaterialsHostPixelSample                a type with a member `float2 motionVector`
//   bool MaterialsHostResolvePixel(uint2 pixel, uint64_t visibility, out MaterialsHostPixelSample sample)
//                                           the pixel's evaluated surface and motion; false: nothing to write
//   void MaterialsHostFinishPixel(uint2 pixel, uint64_t visibility, MaterialsHostPixelSample sample)
//                                           after the surface write (the host's debug views)
// and defines MATERIALS_HOST_SURFACE_WRITE as the path of a file the module includes after materialHostSurfaceWrite.hlsli,
// which implements
//   void MaterialsHostWriteSurface(uint2 pixel, MaterialsHostPixelSample sample)
// with the module's write functions.
//
// Why the host resolves and evaluates in one call, not MaterialsHostLoadPixelGeometry: the surface steers the geometry fetch
// (whether world derivatives are needed, how a displaced patch is fetched and shaded), so the fetch cannot finish before the
// surface is known.

#include "MaterialsHost/materials_evaluation.hlsli"
#if !defined(MATERIALS_HOST_SURFACE_WRITE)
#error "materialEvaluation.hlsli: the host writes the surface (MATERIALS_HOST_SURFACE_WRITE); programs evaluate through materialProgramEvaluation.hlsli"
#endif
#include "MaterialsShaders/include/materialHostSurfaceWrite.hlsli"
#include MATERIALS_HOST_SURFACE_WRITE

void MaterialEvaluatePixel(uint2 pixel, uint64_t visibility)
{
    MaterialsHostPixelSample sample;
    if (!MaterialsHostResolvePixel(pixel, visibility, sample))
    {
        return;
    }
    MaterialsHostWriteSurface(pixel, sample);
    MaterialsHostFinishPixel(pixel, visibility, sample);
}

#endif // MATERIALS_MATERIAL_EVALUATION_HLSLI
