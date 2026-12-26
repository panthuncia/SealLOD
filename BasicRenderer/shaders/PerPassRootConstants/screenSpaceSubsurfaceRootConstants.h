#include "rootConstantEncoding.h"

#ifndef __SCREEN_SPACE_SUBSURFACE_ROOT_CONSTANTS_H__
#define __SCREEN_SPACE_SUBSURFACE_ROOT_CONSTANTS_H__

// The screen-space subsurface pass (OP10.8; ScreenSpaceSubsurfacePass.h, Lighting/screenSpaceSubsurface.hlsl) and the deferred
// lighting's split for it (deferred.hlsl). Deferred shading's slots 24-29 are its lighting switches; slot 30 names the split's
// targets, ~0u when the graph has no screen-space subsurface.
#define SS_SUBSURFACE_IRRADIANCE_UAV UintRootConstant30 // deferred and the pass: the split's irradiance (rgb E, a 1), ~0u: no split
#define SS_SUBSURFACE_PARAMETERS_UAV UintRootConstant31 // deferred and the pass: each pixel's profile (ScreenSpaceSubsurfacePack)
#define SS_SUBSURFACE_HISTORY0_UAV UintRootConstant2    // the accumulated diffusion (rgb) and its frame count (a), two frames: the
#define SS_SUBSURFACE_HISTORY1_UAV UintRootConstant3    // frame index's parity writes
#define SS_SUBSURFACE_MOMENTS0_UAV UintRootConstant5    // the diffusion's luminance moments (mean, mean square) and the pixel's linear
#define SS_SUBSURFACE_MOMENTS1_UAV UintRootConstant6    // depth, its taps and frame, two frames the same way: what sizes the next frame's taps
#define SS_SUBSURFACE_LIST_BASE UintRootConstant20      // the Slab pixel lists' general base (slabPixelLists.hlsli), ~0u: the grid
#define SS_SUBSURFACE_LIST_SRV UintRootConstant21       // Builtin::SlabTiles::PixelList's descriptor (declared only with the list)

#endif // __SCREEN_SPACE_SUBSURFACE_ROOT_CONSTANTS_H__
