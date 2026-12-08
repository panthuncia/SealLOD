#ifndef MATERIALS_MATERIAL_DEBUG_HLSLI
#define MATERIALS_MATERIAL_DEBUG_HLSLI

// materials.debug.v1: where the module's material debug views go. The host picks the active view, as the transparency
// module's oit.debug does; the module computes the view's value per pixel and the host stores and displays it in its own
// debug target and format. The host implements (MaterialsHost/materials_debug.hlsli):
//
//   uint MaterialsHostDebugView()          the active material view, a MATERIALS_DEBUG_VIEW_* value (NONE: none of the
//                                          module's views is shown)
//   void MaterialsHostWriteDebugValue(uint2 pixel, float3 value)   a colour-valued view's value at a pixel
//   void MaterialsHostWriteDebugMip(uint2 pixel, uint mip, uint maxMip)   the selected-mip view's value (mip of maxMip)

#define MATERIALS_DEBUG_VIEW_NONE 0u
#define MATERIALS_DEBUG_VIEW_NORMAL 1u            // the shading normal, world space, as n * 0.5 + 0.5
#define MATERIALS_DEBUG_VIEW_METALLIC 2u
#define MATERIALS_DEBUG_VIEW_ROUGHNESS 3u
#define MATERIALS_DEBUG_VIEW_EMISSIVE 4u
#define MATERIALS_DEBUG_VIEW_AO 5u
#define MATERIALS_DEBUG_VIEW_GEOMETRIC_HEIGHT 6u  // the height map's sample at the pixel
#define MATERIALS_DEBUG_VIEW_SELECTED_MIP 7u      // the finest mip the material's samples selected
#define MATERIALS_DEBUG_VIEW_PARALLAX_PIXELS 8u   // where parallax displaced the UVs
#define MATERIALS_DEBUG_VIEW_BASE_COLOR 9u        // the base colour (albedo), linear

#include "MaterialsHost/materials_debug.hlsli"

#endif // MATERIALS_MATERIAL_DEBUG_HLSLI
