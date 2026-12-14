#ifndef HOST_MATERIALS_OVERLAY_LAYER_HLSLI
#define HOST_MATERIALS_OVERLAY_LAYER_HLSLI

// BasicRenderer's pixels for the screen overlay's layers (MaterialsShaders/materialOverlayAccumulate.hlsl; Materials_Overhaul_Plan.md
// OP7.5): a layer's program (a decal's) sees the primary visibility buffer's surface at the pixel, fetched as a program bin's
// triangle pixel is (materials_program_pixel.hlsli), with its UV sets replaced by the layer's box projection
// (MATERIALS_HOST_OVERLAY_LAYER in materials_program_host.hlsli). Pixels the host does not overlay: no surface, SARP grass (an
// external vis key), Reyes patches and voxels (their geometry needs the program's geometry variants, which layers do not have;
// Materials_Cutover.md W row of OP7.5). The normal faces the viewer (a surface seen from behind turns over, as a two-sided
// program's does).

#include "MaterialsHost/materials_program_host.hlsli"
#include "MaterialsShaders/include/slabTypes.hlsli"

void MaterialsHostSetLayerUv(float2 uv, float2 dUVdx, float2 dUVdy)
{
    g_materialsHostLayerUv.uv = uv;
    g_materialsHostLayerUv.dUVdx = dUVdx;
    g_materialsHostLayerUv.dUVdy = dUVdy;
}

bool MaterialsHostResolveLayerPixel(uint2 pixel, uint instanceRow, out MaterialsHostKernelInput input, out MaterialsInstanceRow row,
    out MaterialsOverlayQuery q)
{
    input = (MaterialsHostKernelInput)0;
    row = (MaterialsInstanceRow)0;
    q = (MaterialsOverlayQuery)0;
    Texture2D<uint64_t> visibilityTexture = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PrimaryCamera::VisibilityTexture)];
    const uint64_t visibility = visibilityTexture[pixel];
    if (visibility == 0xFFFFFFFFFFFFFFFF)
    {
        return false;
    }
    float depth;
    uint clusterIndex;
    uint primitive;
    UnpackVisKey(visibility, depth, clusterIndex, primitive);
    if (ClodVisKeyIsExternal(clusterIndex))
    {
        return false;
    }
    if (clusterIndex >= VISBUF_REYES_PATCH_INDEX_BASE && VISBUF_REYES_DICE_QUEUE_DESCRIPTOR_INDEX != 0xFFFFFFFFu)
    {
        return false;
    }
    ByteAddressBuffer visibleClusterBuffer = ResourceDescriptorHeap[VISBUF_VISIBLE_CLUSTERS_BUFFER_DESCRIPTOR_INDEX];
    if (CLodVisibleClusterIsVoxel(CLodLoadVisibleClusterPacked(visibleClusterBuffer, clusterIndex)))
    {
        return false;
    }
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    StructuredBuffer<ClodCamera> cameras = ClodHostCameras();
    const ClodCamera cam = cameras[perFrame.mainCameraIndex];
    if (!ClodFetchVisSample(visibility, pixel, false, cam, input.geo))
    {
        return false;
    }
    MaterialsHostTwoSidedFlip(input.geo, 1u, input.geo.derivativesBackFacing);
    StructuredBuffer<MaterialsInstanceRow> rows = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::Rows)];
    row = rows[instanceRow];
    input.instanceRow = instanceRow;
    q.positionWS = input.geo.positionWS;
    q.dpdxWS = input.geo.dpdxWS;
    q.dpdyWS = input.geo.dpdyWS;
    q.normalWS = input.geo.normalWS;
    q.pixel = pixel;
    q.linearDepth = input.geo.linearDepth;
    return true;
}

#endif // HOST_MATERIALS_OVERLAY_LAYER_HLSLI
