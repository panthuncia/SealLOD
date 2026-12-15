#ifndef HOST_MATERIALS_COMPOSE_HLSLI
#define HOST_MATERIALS_COMPOSE_HLSLI

// BasicRenderer's pixels for the compose pass's Field sources (MaterialsShaders/materialOverlayCompose.hlsl with
// MATERIALS_COMPOSE_FIELD; Materials_Overhaul_Plan.md §7, OP7.6): the primary visibility buffer's surface at the pixel. Its object
// first, from the visible cluster's draw record alone (its stable scene id, which keys the object's overlay record, and the key's
// view depth, which the source's near limit tests), then, only for an object with a record, the fetched surface the source reads,
// as a program bin's triangle pixel fetches it (materials_program_pixel.hlsli). Pixels the host does not compose: no surface,
// SARP grass (an external vis key), Reyes patches and voxels (Materials_Cutover.md W63). The
// normal faces the viewer (a surface seen from behind turns over, as a two-sided program's does).

bool MaterialsHostComposeVisibility(uint2 pixel, out uint64_t visibility, out uint clusterIndex)
{
    clusterIndex = 0u;
    Texture2D<uint64_t> visibilityTexture = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PrimaryCamera::VisibilityTexture)];
    visibility = visibilityTexture[pixel];
    if (visibility == 0xFFFFFFFFFFFFFFFF)
    {
        return false;
    }
    float depth;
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
    return !CLodVisibleClusterIsVoxel(CLodLoadVisibleClusterPacked(visibleClusterBuffer, clusterIndex));
}

bool MaterialsHostComposeObject(uint2 pixel, out uint2 stableSceneId, out float linearDepth)
{
    stableSceneId = uint2(0u, 0u);
    linearDepth = 0.0f;
    uint64_t visibility;
    uint clusterIndex;
    if (!MaterialsHostComposeVisibility(pixel, visibility, clusterIndex))
    {
        return false;
    }
    linearDepth = UnpackVisKeyDepth(visibility);
    // The fetch's draw record (ClodFetchVisKey: the meshlet's objAndMesh.x) and its instance transform's stable scene id, as
    // MaterialsHostStableSceneId reads it.
    const MeshletResolveData md = LoadMeshletResolveData(clusterIndex);
    const ClodInstanceTransform transform = ClodHostLoadInstanceTransform(ClodHostLoadDrawRecord(md.objAndMesh.x).instanceTransformIndex);
    stableSceneId = uint2(transform.stableSceneIdLo, transform.stableSceneIdHi);
    return true;
}

bool MaterialsHostComposeQuery(uint2 pixel, out MaterialsOverlayQuery q)
{
    q = (MaterialsOverlayQuery)0;
    uint64_t visibility;
    uint clusterIndex;
    if (!MaterialsHostComposeVisibility(pixel, visibility, clusterIndex))
    {
        return false;
    }
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    StructuredBuffer<ClodCamera> cameras = ClodHostCameras();
    const ClodCamera cam = cameras[perFrame.mainCameraIndex];
    ClodGeometrySample geo;
    if (!ClodFetchVisSample(visibility, pixel, false, cam, geo))
    {
        return false;
    }
    MaterialsHostTwoSidedFlip(geo, 1u, geo.derivativesBackFacing);
    q.positionWS = geo.positionWS;
    q.dpdxWS = geo.dpdxWS;
    q.dpdyWS = geo.dpdyWS;
    q.normalWS = geo.normalWS;
    q.pixel = pixel;
    q.linearDepth = geo.linearDepth;
    return true;
}

#endif // HOST_MATERIALS_COMPOSE_HLSLI
