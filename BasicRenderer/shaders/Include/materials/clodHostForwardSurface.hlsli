#ifndef BR_CLOD_HOST_FORWARD_SURFACE_HLSLI
#define BR_CLOD_HOST_FORWARD_SURFACE_HLSLI

// BasicRenderer's forward transparent surface (ClodHostForwardSurface, CLodHost/clod_material_resolve.hlsli): the material of a
// forward-rasterized transparent CLod fragment, evaluated from the interpolated raster outputs instead of a visibility key.
// Only the forward transparent raster variant (CLOD_AVBOIT_FORWARD_TRANSPARENT) has those outputs. clodHostResolve.hlsli
// includes this after the resolve family, which supplies everything the body names. The body moved here verbatim and keeps
// its old function name: DXC records inlined function names in the DXIL's alias-scope metadata, so renaming it changes
// the compiled shader (rename it when the shaders change anyway).

#if defined(CLOD_AVBOIT_FORWARD_TRANSPARENT)
bool LoadAVBOITShadingSample(VisBufferPSInput input, uint2 pixel, bool isBackface, out ClodShadingSample sample)
{
    StructuredBuffer<ClodCamera> cameras = ClodHostCameras();
    StructuredBuffer<MaterialInfo> materialDataBuffer = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerMaterialDataBuffer)];

    sample = (ClodShadingSample)0;

    // BR's raster material is its material table row (clodHostMaterial.hlsli): this is BR's own shading, not CLod's.
    const MaterialInfo materialInfo = materialDataBuffer[input.rasterMaterial];
    const uint materialFlags = materialInfo.materialFlags;
#if CLOD_FORWARD_UV_SET_COUNT == 0
    // The raster variant is derived from all bound legacy and OpenPBR texture
    // inputs. Preserve non-texture material features while making texture-only
    // branches compile-time impossible for the zero-UV variant.
    const uint evaluationMaterialFlags = materialFlags & ~(
        MATERIAL_TEXTURED |
        MATERIAL_BASE_COLOR_TEXTURE |
        MATERIAL_NORMAL_MAP |
        MATERIAL_AO_TEXTURE |
        MATERIAL_EMISSIVE_TEXTURE |
        MATERIAL_METALLIC_TEXTURE |
        MATERIAL_ROUGHNESS_TEXTURE |
        MATERIAL_PARALLAX |
        MATERIAL_OPACITY_TEXTURE |
        MATERIAL_HEIGHT_FROM_BASE_ALPHA |
        MATERIAL_OBJECT_SPACE_NORMAL_MAP);
#else
    const uint evaluationMaterialFlags = materialFlags;
#endif
    const float3 worldPosition = input.positionWorldSpace;
    const float3 worldNormal = normalize(input.normalWorldSpace);
    const float3 dpdx = ((evaluationMaterialFlags & (MATERIAL_NORMAL_MAP | MATERIAL_PARALLAX)) != 0u) ? ddx(worldPosition) : 0.0f.xxx;
    const float3 dpdy = ((evaluationMaterialFlags & (MATERIAL_NORMAL_MAP | MATERIAL_PARALLAX)) != 0u) ? ddy(worldPosition) : 0.0f.xxx;
    MaterialUvCache uvCache;
    MaterialUvBindings uvBindings;
    BuildForwardTransparentMaterialUvData(input, materialInfo, evaluationMaterialFlags, uvCache, uvBindings);

    MaterialInputs materialInputs;
#if !defined(CLOD_FORWARD_VERTEX_COLOR) || CLOD_FORWARD_VERTEX_COLOR
    const float3 vertexColor = input.color;
#else
    const float3 vertexColor = 1.0f.xxx;
#endif
    SampleMaterialFromUvCacheRuntime(
        uvCache,
        uvBindings,
        worldNormal,
        worldPosition,
        vertexColor,
        materialInfo,
        evaluationMaterialFlags,
        dpdx,
        dpdy,
        materialInputs);

    const ClodCamera mainCamera = cameras[input.viewID];
    sample.linearDepth = input.linearDepth;
    sample.positionWS = worldPosition;
    sample.positionVS = mul(float4(worldPosition, 1.0f), mainCamera.view).xyz;
    sample.materialFlags = materialFlags;
    // The coat keeps the interpolated normal (MaterialInputs::coatNormalWS), unbent by the base's normal map.
    materialInputs.coatNormalWS = normalize(worldNormal);
    sample.materialInputs = materialInputs;
    return true;
}
#endif

#endif // BR_CLOD_HOST_FORWARD_SURFACE_HLSLI
