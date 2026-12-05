#ifndef VIRTUAL_SHADOW_CASTER_HLSLI
#define VIRTUAL_SHADOW_CASTER_HLSLI

// The names before the virtual shadow map library: include/vsm/vsmWriter.v1.hlsli under its old names, for shaders that have
// not moved to the vsm names yet. New code includes the vsm header.
#include "include/vsm/vsmWriter.v1.hlsli"

#define kVirtualShadowCasterMobilityRigid kVsmWriterMobilityRigid
#define kVirtualShadowCasterMobilitySkinnedOrDeformable kVsmWriterMobilitySkinnedOrDeformable
#define VirtualShadowCasterActiveBlockAcceptsPage VsmWriterActiveBlockAcceptsPage
#define VirtualShadowCasterBuildBlockClipDistances VsmWriterBuildBlockClipDistances
#define VirtualShadowCasterUsesDynamicLayer VsmWriterUsesDynamicLayer
#define VirtualShadowCasterWriteDepth VsmWriterWriteDepth
#define VirtualShadowCasterWriteDepthAtVirtualTexel VsmWriterWriteDepthAtVirtualTexel

#endif // VIRTUAL_SHADOW_CASTER_HLSLI
