#ifndef CLOD_TRANSPARENT_SURFACE_HLSLI
#define CLOD_TRANSPARENT_SURFACE_HLSLI

// The surface behind a transparent CLod fragment, for the transparency module's host shading (host/oit_shading.hlsli). The
// forward transparent raster variant (CLOD_AVBOIT_FORWARD_TRANSPARENT) asks the host to evaluate it from the interpolated
// raster outputs; the visibility variant resolves the fragment's visibility key. Either way the surface is the host's.

#include "host/clod_material_resolve.hlsli"

// The visibility variant's function keeps its old name, LoadAVBOITShadingSample: DXC records inlined function names in the
// DXIL's alias-scope metadata, so renaming it changes the compiled shader. Call sites use ClodLoadTransparentSurface.
#if defined(CLOD_AVBOIT_FORWARD_TRANSPARENT)
#define ClodLoadTransparentSurface ClodHostForwardSurface
#else
#define ClodLoadTransparentSurface LoadAVBOITShadingSample
bool LoadAVBOITShadingSample(VisBufferPSInput input, uint2 pixel, bool isBackface, uint primID, out ClodHostSurface sample)
{
    return ClodHostResolveSurfaceFromVisKey(
        PackVisKey(input.linearDepth, input.visibleClusterIndex, primID),
        pixel,
        isBackface,
        sample);
}
#endif

#endif // CLOD_TRANSPARENT_SURFACE_HLSLI
