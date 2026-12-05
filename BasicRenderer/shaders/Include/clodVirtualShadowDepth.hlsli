#ifndef CLOD_VIRTUAL_SHADOW_DEPTH_HLSLI
#define CLOD_VIRTUAL_SHADOW_DEPTH_HLSLI

// The names before the virtual shadow map library: include/vsm/vsmDepth.hlsli under its old names, for shaders that have
// not moved to the vsm names yet. New code includes the vsm header.
#include "include/vsm/vsmDepth.hlsli"

#define CLodVirtualShadowDecodeDepth VsmDecodeDepth
#define CLodVirtualShadowDepthToCachedPageSpace VsmDepthToCachedPageSpace
#define CLodVirtualShadowEncodeDepth VsmEncodeDepth
#define CLodVirtualShadowRebaseCachedDepthToCurrentPageSpace VsmRebaseCachedDepthToCurrentPageSpace
#define kCLodVirtualShadowClearedDepth kVsmClearedDepth
#define kCLodVirtualShadowFixedDepthInvScale kVsmFixedDepthInvScale
#define kCLodVirtualShadowFixedDepthMax kVsmFixedDepthMax
#define kCLodVirtualShadowFixedDepthScale kVsmFixedDepthScale
#define kCLodVirtualShadowMissingDepth kVsmMissingDepth

#endif // CLOD_VIRTUAL_SHADOW_DEPTH_HLSLI
