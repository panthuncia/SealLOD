#ifndef HOST_MATERIALS_SURFACE_HLSLI
#define HOST_MATERIALS_SURFACE_HLSLI

// BasicRenderer's surface targets for the module's surface write (MaterialsShaders/include/materialSurfaceWrite.hlsli): the
// Builtin::Surface names its graph registers the module's targets under (SurfaceContract.h's names, generated
// BuiltinResources.h).

#include "include/cbuffers.hlsli"

uint MaterialsHostSurfaceTarget(uint target)
{
    switch (target)
    {
    case MATERIAL_SURFACE_TARGET_BASE_COLOR_OPACITY:
        return ResourceDescriptorIndex(Builtin::Surface::BaseColorOpacity);
    case MATERIAL_SURFACE_TARGET_NORMAL_ROUGHNESS:
        return ResourceDescriptorIndex(Builtin::Surface::NormalRoughness);
    case MATERIAL_SURFACE_TARGET_SPECULAR_AO:
        return ResourceDescriptorIndex(Builtin::Surface::SpecularAo);
    case MATERIAL_SURFACE_TARGET_EMISSIVE:
        return ResourceDescriptorIndex(Builtin::Surface::Emissive);
    case MATERIAL_SURFACE_TARGET_MOTION:
        return ResourceDescriptorIndex(Builtin::Surface::Motion);
    case MATERIAL_SURFACE_TARGET_PAYLOAD0:
        return ResourceDescriptorIndex(Builtin::Surface::Payload0);
    case MATERIAL_SURFACE_TARGET_PAYLOAD1:
        return ResourceDescriptorIndex(Builtin::Surface::Payload1);
    case MATERIAL_SURFACE_TARGET_IDENTITY:
        return ResourceDescriptorIndex(Builtin::Surface::Identity);
    case MATERIAL_SURFACE_TARGET_RECORDS:
        return ResourceDescriptorIndex(Builtin::Surface::Records);
    case MATERIAL_SURFACE_TARGET_SLAB_HEADER:
        return ResourceDescriptorIndex(Builtin::Surface::SlabHeader);
    case MATERIAL_SURFACE_TARGET_SLAB_FUZZ:
        return ResourceDescriptorIndex(Builtin::Surface::SlabFuzz);
    case MATERIAL_SURFACE_TARGET_SLAB_GLINT:
        return ResourceDescriptorIndex(Builtin::Surface::SlabGlint);
    case MATERIAL_SURFACE_TARGET_SLAB_EXT:
        return ResourceDescriptorIndex(Builtin::Surface::SlabExt);
    default:
        return 0xFFFFFFFFu;
    }
}

#endif // HOST_MATERIALS_SURFACE_HLSLI
