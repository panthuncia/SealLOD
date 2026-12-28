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
    // The fetch's draw record (ClodFetchVisKey: the meshlet's drawcallAndMeshlet.x) and its instance transform's stable scene id, as
    // MaterialsHostStableSceneId reads it.
    const MeshletResolveData md = LoadMeshletResolveData(clusterIndex);
    const ClodInstanceTransform transform = ClodHostLoadInstanceTransform(ClodHostLoadDrawRecord(md.drawcallAndMeshlet.x).instanceTransformIndex);
    stableSceneId = uint2(transform.stableSceneIdLo, transform.stableSceneIdHi);
    return true;
}

// The pixel's point from its view depth alone, for the band test (the position as deferred lighting reconstructs it).
MaterialsOverlayQuery MaterialsHostComposePoint(uint2 pixel, float linearDepth)
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    StructuredBuffer<ClodCamera> cameras = ClodHostCameras();
    const uint camera = perFrame.mainCameraIndex;
    const float2 uv = (float2(pixel) + 0.5f) / float2(perFrame.screenResX, perFrame.screenResY);
    const float2 ndc = float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f);
    const row_major float4x4 projectionInverse = cameras[camera].projectionInverse;
    const float3 positionVS = float3(ndc.x * projectionInverse[0][0], ndc.y * projectionInverse[1][1], -1.0f) * linearDepth;
    MaterialsOverlayQuery q = (MaterialsOverlayQuery)0;
    q.positionWS = mul(float4(positionVS, 1.0f), cameras[camera].viewInverse).xyz;
    q.viewWS = normalize(cameras[camera].positionWorldSpace.xyz - q.positionWS);
    q.normalWS = q.viewWS;
    q.pixel = pixel;
    q.linearDepth = linearDepth;
    q.bound = true;
    return q;
}

// Interleaved gradient noise, moved each frame.
float MaterialsHostComposeNoise(uint2 pixel)
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    const float2 p = float2(pixel) + 5.588238f * float(perFrame.frameIndex % 64u);
    return frac(52.9829189f * frac(dot(p, float2(0.06711056f, 0.00583715f))));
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
    const float3 toViewer = cam.positionWorldSpace.xyz - geo.positionWS;
    const float toViewerLengthSq = dot(toViewer, toViewer);
    q.viewWS = toViewerLengthSq > 1.0e-12f ? toViewer * rsqrt(toViewerLengthSq) : geo.normalWS;
    q.pixel = pixel;
    q.linearDepth = geo.linearDepth;
    q.bound = false;
    return true;
}

// A composed pixel lit at its source (OP7.6b, R5's CS-1: the terrain's surface where the view ray meets it): the linear depth map,
// which lighting reconstructs the position from, takes that point's view depth. Along one view ray the linear depth is
// proportional to the distance from the eye, so the point viewDistance nearer the eye has the sample's depth scaled by what is
// left of the distance.
#define MATERIALS_HOST_COMPOSE_LIT_AT 1
void MaterialsHostComposeLitAt(uint2 pixel, MaterialsOverlayQuery q, float viewDistance)
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    StructuredBuffer<ClodCamera> cameras = ClodHostCameras();
    const float eyeDistance = length(cameras[perFrame.mainCameraIndex].positionWorldSpace.xyz - q.positionWS);
    if (!(eyeDistance > 0.0f))
    {
        return;
    }
    RWTexture2D<float> linearDepth = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PrimaryCamera::LinearDepthMap)];
    linearDepth[pixel] = q.linearDepth * saturate(1.0f - viewDistance / eyeDistance);
}

#endif // HOST_MATERIALS_COMPOSE_HLSLI
