// VSM_RECEIVER_TELEMETRY comes from PSOManager::CreateDeferredPSO, only with SARP_CLOD_VSM_FRAME_TELEMETRY: it
// reads Builtin::Shadows::VsmReceiverHistory, which exists and is declared (DeferredShadingPass) only then.
// Every pixel is lit through the shared closure API (lighting.hlsli lightFragmentSurface) from its stored surface, storage
// layout 7 (include/slab/formSurface.hlsli); DeferredShadingPass declares Materials::Slab::* and the surface.
#define LIGHTING_SLAB_SURFACES 1
#define LIGHTING_FORM_SURFACES 1
// Dispatch classification (P4.2, SlabTileClassificationPasses.h): DEFERRED_DISPATCH 0 shades the screen grid, 1 the tiles
// listed in Builtin::SlabTiles::TileList from GetRootDeferredTileListBase(), 2 the pixels listed in Builtin::SlabTiles::PixelList,
// whose general base GetRootDeferredTileListBase() is (slabPixelLists.hlsli). DEFERRED_LIST is the class's list.
// DEFERRED_FORM_CLASS compiles one lighting class (MATERIALS_LIGHTING_*, plan §6.3): 2 simple (pixels of another class are
// skipped: the pixel lists shade them), 3 small, 4 general, 5 general with 4 closures, these three without closure
// extensions; with extensions: 6 a pixel of one closure (D133), 7 small, 8 and 9 a pixel of 3 and of 4 closures; 10 a complex pixel of one closure without
// extensions. Undefined, any pixel (the grid and complex-tile
// dispatches; the complex tiles skip 4-closure pixels, which the general4 pixel list shades in the tiles mode too).
// DEFERRED_SUN_SHADOW splits the grid's simple class in two where the sun has a virtual shadow map: 1 writes only the sun's shadow of each
// pixel to GetRootDeferredSunShadow(), 2 reads it from there and does everything else. 0, the other dispatches, does both at once. Together
// they need more than 128 registers, and a shader core then holds 24 waves in place of 32 (docs/deferred-shading-optimization-experiments.md).
#if !defined(DEFERRED_SUN_SHADOW)
#define DEFERRED_SUN_SHADOW 0
#endif
#if !defined(DEFERRED_DISPATCH)
#define DEFERRED_DISPATCH 0
#endif
#define MATERIALS_STORED_LAYER_SCALES 1 // every pixel is a stored one (layout 13)
#if defined(DEFERRED_FORM_CLASS) && DEFERRED_FORM_CLASS == 5
// The general class's 4-closure pixels (compiled programs; docs/material/Materials_Program_Bins.md): the general surface sized
// for the format's 4 closures.
#define FORM_SURFACE_CLASS 4
#define MATERIALS_FORM_MAX_CLOSURES 4
#define FORM_SURFACE_EXTENSIONS 0
#elif defined(DEFERRED_FORM_CLASS) && DEFERRED_FORM_CLASS == 8
#define FORM_SURFACE_CLASS 4
#elif defined(DEFERRED_FORM_CLASS) && DEFERRED_FORM_CLASS == 9
#define FORM_SURFACE_CLASS 4
#define MATERIALS_FORM_MAX_CLOSURES 4
#elif defined(DEFERRED_FORM_CLASS) && DEFERRED_FORM_CLASS == 6
// The pixels of one closure with extensions (slabTileClassify.hlsl's single list; D133): the general surface sized for one closure. Sized
// for 3, an anisotropic or F82 metal's deferred shading cost 3.4x (stochastic mode) on a full-screen card.
#define FORM_SURFACE_CLASS 4
#define MATERIALS_FORM_MAX_CLOSURES 1
#elif defined(DEFERRED_FORM_CLASS) && DEFERRED_FORM_CLASS == 10
// One closure whose F90 is its own, so the guide targets do not hold it: a layered material fitted to one slab, mostly.
#define FORM_SURFACE_CLASS 4
#define MATERIALS_FORM_MAX_CLOSURES 1
#define FORM_SURFACE_EXTENSIONS 0
#elif defined(DEFERRED_FORM_CLASS) && DEFERRED_FORM_CLASS == 7
#define FORM_SURFACE_CLASS 3
#elif defined(DEFERRED_FORM_CLASS)
#define FORM_SURFACE_CLASS DEFERRED_FORM_CLASS
#if DEFERRED_FORM_CLASS == 3 || DEFERRED_FORM_CLASS == 4
// Most layered pixels have no extension, and code they cannot reach was half their shading (D176).
#define FORM_SURFACE_EXTENSIONS 0
#endif
#if DEFERRED_FORM_CLASS == 2
#define SLAB_SURFACE_MAX_CLOSURES 1
// The simple class's closure comes from the guide targets, which hold no transmission (OP10.5).
#define SLAB_SURFACE_TRANSMISSION 0
#endif
#endif
#include "include/slab/formPermutation.hlsli"
#include "include/vertex.hlsli"
#include "include/utilities.hlsli"
#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "include/materialflags.hlsli"
#include "include/lighting.hlsli"
#include "include/gammaCorrection.hlsli"
#include "include/outputTypes.hlsli"
#include "include/debugPayload.hlsli"
#include "include/materials/materialDebugViews.hlsli"
#include "PerPassRootConstants/screenSpaceSubsurfaceRootConstants.h"
#if FORM_SURFACE_SUBSURFACE_ANY
#include "MaterialsShaders/include/slabSubsurfaceHybrid.hlsli"
#include "include/screenSpaceSubsurface.hlsli"

#endif

// The module's surface views (materialDebug.hlsli) from the stored guide targets, for every writer's pixels
// (MaterialsDebugViewFromSurface; Materials_Cutover.md stage 14b).
void DeferredWriteMaterialDebugView(uint2 pixel)
{
    Texture2D<float4> baseColor = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::BaseColorOpacity)];
    Texture2D<float4> normalRoughness = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::NormalRoughness)];
    Texture2D<float4> specularAo = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::SpecularAo)];
    Texture2D<float4> emissive = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::Emissive)];
    float3 value;
    if (MaterialsDebugViewFromSurface(BrMaterialDebugView(), baseColor[pixel], normalRoughness[pixel], specularAo[pixel], emissive[pixel], value))
    {
        BrWriteMaterialDebugValue(pixel, value);
    }
}

// DEFERRED_SHADOWING_MODE (SHADOWING_MODE_*) is set by PSOManager::CreateDeferredPSO for a variant compiled for one
// shadowing mode, which folds the other modes' code out; without it the mode comes from the root constants.
uint DeferredShadowingMode()
{
#if defined(DEFERRED_SHADOWING_MODE)
    return DEFERRED_SHADOWING_MODE;
#else
    return GetRootShadowingMode();
#endif
}

#if FORM_SURFACE_SUBSURFACE_ANY
#if !defined(LIGHTING_NO_VIRTUAL_SHADOW_MAPS)
// The thickness toward the sun at a receiver (OP10.8; Golubev 2018's thick-object transmission): its depth in the virtual shadow
// map's light view less the nearest occluder's there, both of the clipmap the lookup sampled. False where the map has no depth.
bool DeferredSubsurfaceSunThickness(float3 positionWS, float3 normalWS, out float thickness)
{
    thickness = 0.0f;
    StructuredBuffer<VsmClipmapInfo> clipmapInfos = ResourceDescriptorHeap[ResourceDescriptorIndex(Vsm::ClipmapInfo)];
    ConstantBuffer<VsmFrameInfo> vsmFrame = VsmFrameBuffer();
    StructuredBuffer<VsmSliceCamera> sliceCameras = ResourceDescriptorHeap[ResourceDescriptorIndex(Vsm::SliceCameras)];
    StructuredBuffer<VsmPhysicalPageInfo> physicalPageInfo = ResourceDescriptorHeap[ResourceDescriptorIndex(Vsm::PhysicalPageInfo)];
    Texture2DArray<uint> pageTable = ResourceDescriptorHeap[ResourceDescriptorIndex(Vsm::PageTable)];
    Texture2D<uint> physicalPages = ResourceDescriptorHeap[ResourceDescriptorIndex(Vsm::PhysicalPages)];
    const uint clipmaps = min(vsmFrame.directionalClipmapCount, kVsmClipmapCount);
    VsmReceiverDebugInfo debugInfo;
    const VsmReceiverLookupResult lookup = VsmReceiverLookupDirectionalOcclusion(positionWS, normalWS, clipmaps, clipmapInfos, vsmFrame.primary,
        sliceCameras, physicalPageInfo, pageTable, physicalPages, float2(0.0f, 0.0f), debugInfo);
    if (lookup.valid == 0u || lookup.depthAvailable == 0u || lookup.sampledClipmapIndex >= clipmaps)
    {
        return false;
    }
    const float depth = -mul(float4(positionWS, 1.0f), sliceCameras[lookup.sampledClipmapIndex].view).z;
    thickness = max(depth - lookup.closestDepth, 0.0f);
    return true;
}

// The same toward a spot or point light with virtual shadow map faces from firstSlice on, along the ray to the light: the receiver's
// depth in its face less the nearest occluder's, in the mip the lit lookup reads (vsmReceiver.hlsli VsmLocalOcclusion).
bool DeferredSubsurfaceLocalThickness(uint firstSlice, float3 positionWS, float pixelWorldSize, out float thickness)
{
    thickness = 0.0f;
    if (firstSlice < kVsmFirstLocalSlice || firstSlice >= kVsmMaxSliceCount)
    {
        return false;
    }
    StructuredBuffer<VsmClipmapInfo> clipmapInfos = ResourceDescriptorHeap[ResourceDescriptorIndex(Vsm::ClipmapInfo)];
    StructuredBuffer<VsmSliceCamera> sliceCameras = ResourceDescriptorHeap[ResourceDescriptorIndex(Vsm::SliceCameras)];
    Texture2DArray<uint> pageTable = ResourceDescriptorHeap[ResourceDescriptorIndex(Vsm::PageTable)];
    Texture2D<uint> physicalPages = ResourceDescriptorHeap[ResourceDescriptorIndex(Vsm::PhysicalPages)];
    const VsmClipmapInfo firstInfo = clipmapInfos[firstSlice];
    if (!VsmClipmapIsValid(firstInfo) || !VsmClipmapIsLocal(firstInfo))
    {
        return false;
    }
    const float3 fromLight = positionWS - float3(firstInfo.worldOriginX, firstInfo.worldOriginY, firstInfo.worldOriginZ);
    const float lightDistance = length(fromLight);
    if (lightDistance > firstInfo.depthNear + firstInfo.depthRange)
    {
        return false;
    }
    const uint face = (firstInfo.flags & kVsmClipmapCubeFlag) != 0u ? VsmReceiverCubeFace(fromLight) : 0u;
    const uint faceFirstSlice = firstSlice + face * kVsmLocalSlicesPerFace;
    if (faceFirstSlice >= kVsmMaxSliceCount)
    {
        return false;
    }
    const VsmClipmapInfo faceInfo = clipmapInfos[faceFirstSlice];
    float2 faceUv;
    float viewDepth;
    if (!VsmClipmapIsValid(faceInfo) || !VsmReceiverProjectToLocalFace(positionWS, sliceCameras[faceFirstSlice], faceUv, viewDepth))
    {
        return false;
    }
    [loop]
    for (uint mip = VsmLocalSelectMip(VsmLocalContinuousMip(pixelWorldSize, faceInfo.texelWorldSize * viewDepth, faceInfo.directionalLodBias));
        mip < kVsmLocalMipCount; ++mip)
    {
        uint2 cachedPageCoord = 0xFFFFFFFFu.xx;
        uint cachedPageEntry = 0u;
        const uint depthBits = VsmReceiverLoadLocalFaceDepth(faceFirstSlice, mip, faceUv, faceInfo, pageTable, physicalPages,
            cachedPageCoord, cachedPageEntry);
        if (depthBits == kVsmMissingDepth)
        {
            continue;
        }
        if (depthBits == kVsmClearedDepth)
        {
            return false;
        }
        // Face depths run along the face's axis; the ray to the light is longer by distance / depth.
        thickness = max(viewDepth - VsmDecodeDepth(depthBits, faceInfo), 0.0f) * lightDistance / max(viewDepth, 1.0e-6f);
        return true;
    }
    return false;
}

// The light one light sends through the surface from behind, per unit albedo: zero when it lights the front, or no virtual shadow map
// tells the thickness.
float3 DeferredSubsurfaceTransmittedLight(uint lightIndex, uint sunIndex, float3 positionWS, float3 n, float3 d, float pixelWorldSize)
{
    StructuredBuffer<LightInfo> lights = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Light::InfoBuffer)];
    const LightInfo info = lights[lightIndex];
    const bool directional = info.type == LIGHT_TYPE_DIRECTIONAL;
    if (directional ? lightIndex != sunIndex : info.shadowViewInfoIndex < 0)
    {
        return 0.0f.xxx;
    }
    const LightFragmentData light = EvaluateLightAtPoint(info, positionWS);
    const float back = saturate(-dot(n, light.lightToFrag));
    if (back <= 0.0f || !LightInRange(info, light) || !any(LightIncidentRadiance(light) > 0.0f))
    {
        return 0.0f.xxx;
    }
    float thickness;
    bool known;
    [branch]
    if (directional)
    {
        known = DeferredSubsurfaceSunThickness(positionWS, -n, thickness);
    }
    else
    {
        known = DeferredSubsurfaceLocalThickness((uint)info.shadowViewInfoIndex, positionWS, pixelWorldSize, thickness);
    }
    return known ? ScreenSpaceSubsurfaceTransmittance(thickness, d) * LightIncidentRadiance(light) * (back / 3.14159265359f) : 0.0f.xxx;
}
#endif

// OP10.8: the screen-space subsurface's split (ScreenSpaceSubsurfacePass.h). Lighting shaded the SUBSURFACE closure's local fallback,
// a diffuse of albedo p0 holding w A. The pass replaces its multiple scattering, w E_ms (E_ms = A x the profile's share), lit at the
// pixel by the same light spread over the profile: so this writes the pixel's diffuse light per unit albedo, E = D (w A / p0) / (w A)
// (D the diffuse lobes' light), and the profile the pass reads. Single scattering stays local in lighting. With the virtual shadow
// map, a light behind the surface adds its transmission through the thickness toward it (the profile's slab transmittance, Golubev 2018):
// into E, so the pass spreads it, and its local share w E_ms E_t to the light here, which the pass's local term takes back out.
float3 DeferredScreenSpaceSubsurface(uint2 pixel, uint header, FormSurface surface, FragmentInfo fragment, Camera mainCamera, float3 diffuse)
{
    RWTexture2D<float4> irradiance = ResourceDescriptorHeap[SS_SUBSURFACE_IRRADIANCE_UAV];
    RWTexture2D<uint4> parameters = ResourceDescriptorHeap[SS_SUBSURFACE_PARAMETERS_UAV];
    SlabSurfaceClosure closure;
    uint closureIndex;
    uint4 words;
    float w;
    if (!FormSurfaceSubsurfaceOf(surface, header, pixel, closure, closureIndex, words, w))
    {
        irradiance[pixel] = 0.0f.xxxx;
        parameters[pixel] = 0u.xxxx;
        return 0.0f.xxx;
    }
    float3 sigmaA, sigmaS;
    float g;
    FormSurfaceDecodeSubsurface(words, sigmaA, sigmaS, g);
    const float3 A = SlabSubsurfaceMultipleScatteringAlbedo(sigmaS / max(sigmaA + sigmaS, 1.0e-20f), g);
    const SlabSubsurfaceProfile profile = SlabSubsurfaceMultipleProfile(sigmaS, sigmaA + sigmaS, g);
    const float3 share = w * A;
    const float3 n = normalize(closure.normal);
    float3 E = diffuse * saturate(share / max(closure.p0.rgb, 1.0e-4f.xxx)) / max(share, 1.0e-4f.xxx);
    float3 added = 0.0f.xxx;
#if !defined(LIGHTING_NO_VIRTUAL_SHADOW_MAPS)
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    if (DeferredShadowingMode() == SHADOWING_MODE_VIRTUAL_SHADOW_MAPS && GetRootEnablePunctualLights())
    {
        const float pixelWorldSize = abs(fragment.fragPosViewSpace.z) * 2.0f /
            max(abs(mainCamera.projection[1][1]) * (float)max(perFrame.screenResY, 1u), 1.0e-6f);
        float3 transmitted = 0.0f.xxx;
#if defined(PSO_CLUSTERED_LIGHTING)
        const LightGridRange lightRange = LightGridLoadRange(fragment.pixelCoords, fragment.fragPosViewSpace.z, perFrame, mainCamera);
        for (uint i = 0u; i < lightRange.count; ++i)
        {
            const uint lightIndex = LightGridLight(lightRange, i);
#else
        StructuredBuffer<uint> activeLightIndices = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Light::ActiveLightIndices)];
        for (uint i = 0u; i < perFrame.numLights; ++i)
        {
            const uint lightIndex = activeLightIndices[i];
#endif
            transmitted += DeferredSubsurfaceTransmittedLight(lightIndex, perFrame.sunLightIndex, fragment.fragPosWorldSpace, n, profile.d,
                pixelWorldSize);
        }
        // The lit diffuse has the closure's area weight and covers; the light through the object takes them here.
        transmitted *= FormSurfaceSubsurfaceTransfer(surface, closureIndex);
        E += transmitted;
        added = w * profile.energy * transmitted;
    }
#endif
    irradiance[pixel] = float4(E, 1.0f);
    parameters[pixel] = ScreenSpaceSubsurfacePack(w * profile.energy, profile.d, n);
    return added;
}
#endif

#if DEFERRED_DISPATCH != 0
#include "include/slabPixelLists.hlsli"
#if DEFERRED_DISPATCH == 1 && !defined(DEFERRED_FORM_CLASS)
#define DEFERRED_LIST SLAB_LIST_COMPLEX_TILES
#elif DEFERRED_DISPATCH == 1
#define DEFERRED_LIST SLAB_LIST_SIMPLE_TILES
#elif DEFERRED_FORM_CLASS == 3
#define DEFERRED_LIST SLAB_LIST_SMALL
#elif DEFERRED_FORM_CLASS == 4
#define DEFERRED_LIST SLAB_LIST_GENERAL
#elif DEFERRED_FORM_CLASS == 5
#define DEFERRED_LIST SLAB_LIST_GENERAL4
#elif DEFERRED_FORM_CLASS == 6
#define DEFERRED_LIST SLAB_LIST_SINGLE
#elif DEFERRED_FORM_CLASS == 7
#define DEFERRED_LIST SLAB_LIST_SMALL_EXTENDED
#elif DEFERRED_FORM_CLASS == 8
#define DEFERRED_LIST SLAB_LIST_GENERAL_EXTENDED
#elif DEFERRED_FORM_CLASS == 9
#define DEFERRED_LIST SLAB_LIST_GENERAL4_EXTENDED
#elif DEFERRED_FORM_CLASS == 10
#define DEFERRED_LIST SLAB_LIST_PLAIN_SINGLE
#else
#error A pixel list dispatch needs a class that has a list.
#endif
#endif

// The pixel this thread shades, or false when it shades none.
bool DeferredPixel(uint3 dispatchThreadId, uint3 groupId, uint3 groupThreadId, out uint2 pixel)
{
#if DEFERRED_DISPATCH == 1
    uint2 tile;
    const bool listed = SlabListTile(ResourceDescriptorIndex(Builtin::SlabTiles::PixelList), ResourceDescriptorIndex(Builtin::SlabTiles::TileList),
        DEFERRED_LIST, GetRootDeferredTileListBase(), groupId.xy, tile);
    pixel = tile * 8u + groupThreadId.xy;
    return listed;
#elif DEFERRED_DISPATCH == 2
    return SlabListPixel(ResourceDescriptorIndex(Builtin::SlabTiles::PixelList), DEFERRED_LIST, GetRootDeferredTileListBase(), groupId.xy,
        groupThreadId.xy, pixel);
#else
    pixel = dispatchThreadId.xy;
    return true;
#endif
}

[numthreads(8, 8, 1)]
void DeferredCSMain(uint3 dispatchThreadId : SV_DispatchThreadID, uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
{
    
    ConstantBuffer<PerFrameBuffer> perFrameBuffer = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];

    uint screenW = perFrameBuffer.screenResX;
    uint screenH = perFrameBuffer.screenResY;

    uint2 pixel;
    if (!DeferredPixel(dispatchThreadId, groupId, groupThreadId, pixel) || pixel.x >= screenW || pixel.y >= screenH)
    {
        return;
    }
    const uint header = FormSurfaceHeader(pixel);
    {
#if defined(DEFERRED_FORM_CLASS) && DEFERRED_FORM_CLASS == 2
        if (MaterialsClassifyHeader(header) > MATERIALS_LIGHTING_SIMPLE)
        {
            return;
        }
#elif DEFERRED_DISPATCH == 1 && !defined(DEFERRED_FORM_CLASS)
        // A complex tile's 4-closure pixels are the general4 pixel list's (slabTileClassify.hlsl): this surface holds 3.
        if (MaterialsClassifyHeader(header) == MATERIALS_LIGHTING_GENERAL && MaterialsHeaderClosures(header) > 3u)
        {
            return;
        }
#endif
        // A domain pixel (layout 5, P5b.3) is its contributor's to light: generic lighting gives it only its stored emission.
        // Domain pixels are never complex, so the simple class (or the full-screen dispatch) takes them.
        if (MaterialsHeaderIsDomain(header))
        {
#if DEFERRED_SUN_SHADOW != 1
            Texture2D<float4> emissiveTexture = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::Emissive)];
            RWTexture2D<float4> domainTarget = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Color::HDRColorTarget)];
            domainTarget[pixel] = float4(emissiveTexture[pixel].rgb, 1.0f);
            if (perFrameBuffer.outputType != OUTPUT_COLOR)
            {
                DeferredWriteMaterialDebugView(pixel);
            }
#endif
            return;
        }
    }
    float2 uv = (float2(pixel) + 0.5f) / float2(screenW, screenH);
    uv.y = 1.0f - uv.y;

    StructuredBuffer<Camera> cameras = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::CameraBuffer)];
    Camera mainCamera = cameras[perFrameBuffer.mainCameraIndex];
    
    Texture2D<float> depthTexture = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PrimaryCamera::LinearDepthMap)];
    float depth = depthTexture[pixel];
    if (asuint(depth) == 0x7F7FFFFF) // TODO: When we need more shading paths, we will move to prefix sum and indirect dispatch
    {
#if DEFERRED_SUN_SHADOW != 1
        if (GetRootEnableSkybox())
        {
            const float2 ndc = uv * 2.0f - 1.0f;
            const float3 viewDir = normalize(float3(
                ndc.x * mainCamera.projectionInverse[0][0],
                ndc.y * mainCamera.projectionInverse[1][1],
                -1.0f));
            const float3 worldDir = normalize(mul(float4(viewDir, 0.0f), mainCamera.viewInverse).xyz);

            const float3 currentViewDir = normalize(mul(float4(worldDir, 0.0f), mainCamera.view).xyz);
            const float4 currentClip = mul(float4(currentViewDir, 1.0f), mainCamera.unjitteredProjection);
            const float2 currentNdc = currentClip.xy / max(abs(currentClip.w), 1e-6f);

            const float3 prevViewDir = normalize(mul(float4(worldDir, 0.0f), mainCamera.prevView).xyz);
            const float4 prevClip = mul(float4(prevViewDir, 1.0f), mainCamera.prevUnjitteredProjection);
            const float2 prevNdc = prevClip.xy / max(abs(prevClip.w), 1e-6f);

            StructuredBuffer<EnvironmentInfo> environmentInfo =
                ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Environment::InfoBuffer)];
            const EnvironmentInfo envInfo = environmentInfo[perFrameBuffer.activeEnvironmentIndex];
            TextureCube<float4> skyboxTexture = ResourceDescriptorHeap[envInfo.cubeMapDescriptorIndex];

            RWTexture2D<float4> hdrTarget =
                ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Color::HDRColorTarget)];
            hdrTarget[pixel] = float4(skyboxTexture.SampleLevel(g_linearClamp, worldDir, 0.0f).rgb, 1.0f);

            RWTexture2D<float2> motionVectors =
                ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Surface::Motion)];
            motionVectors[pixel] = currentNdc - prevNdc;
        }
#endif
        return;
    }
    
    //float linearZ = unprojectDepth(depth, mainCamera.zNear, mainCamera.zFar);
    float linearZ = depth;

    float2 ndc = uv * 2.0f - 1.0f;
    // The renderer's infinite reverse-Z perspective projection has no skew or
    // jitter terms: projectionInverse transforms (ndc, 1, 1) to
    // (ndc.x / xScale, ndc.y / yScale, -1, 0). Reconstruct that ray directly
    // instead of issuing a general 4x4 matrix multiply.
    float3 positionVS = float3(
        ndc.x * mainCamera.projectionInverse[0][0],
        ndc.y * mainCamera.projectionInverse[1][1],
        -1.0f) * linearZ;

    float4 worldPosH = mul(float4(positionVS, 1.0f), mainCamera.viewInverse);
    float3 positionWS = worldPosH.xyz;

    float3 viewDirWS = mul(
        float4(normalize(-positionVS), 0.0f),
        mainCamera.viewInverse).xyz;

    DirectLightingOptions lightingOptions = MakeDirectLightingOptions(GetRootEnablePunctualLights(), DeferredShadowingMode());
#if DEFERRED_SUN_SHADOW != 2
    if (GetRootEnableRayTracedSunShadow() && DeferredShadowingMode() == SHADOWING_MODE_VIRTUAL_SHADOW_MAPS)
    {
        // The ray traced sun mask covers what the shadow map's pages leave out; the loop combines the two by max.
        Texture2D<float> rayTracedSun = ResourceDescriptorHeap[OptionalResourceDescriptorIndex(Builtin::RayTracing::SunShadow)];
        lightingOptions.sunOcclusion = rayTracedSun[pixel];
    }
#endif
    FragmentInfo fragmentInfo;
    FormSurface surface;
    uint2 surfacePixel = pixel;
#if DEFERRED_SUN_SHADOW == 2
    // With the ray traced mask in it.
    RWTexture2D<float> sunShadow = ResourceDescriptorHeap[GetRootDeferredSunShadow()];
    lightingOptions.sunOcclusion = sunShadow[pixel];
    lightingOptions.sunShadowKnown = true;
#elif !defined(LIGHTING_NO_VIRTUAL_SHADOW_MAPS)
    // The sun's shadow map lookup with nothing but the pixel's position held through it (LightingSunShadowFirst).
    [branch]
    if (lightingOptions.virtualShadowMaps)
    {
        GetFragmentInfoCanonicalSurface(pixel, viewDirWS, positionVS, positionWS, GetRootScreenSpaceAOMode(), fragmentInfo);
        if (FormSurfaceLoad(fragmentInfo, header, surface))
        {
            LightingSunShadowFirst(fragmentInfo, surface, mainCamera, lightingOptions);
        }
#if DEFERRED_SUN_SHADOW == 1
        RWTexture2D<float> sunShadow = ResourceDescriptorHeap[GetRootDeferredSunShadow()];
        sunShadow[pixel] = lightingOptions.sunOcclusion;
        // The virtual shadow map's debug views show the lookup, which the second dispatch does not make.
        if (lightingOptions.sunShadowDebugPayload.x != DEBUG_SENTINEL)
        {
            RWTexture2D<uint2> sunDebug = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::DebugVisualization)];
            WriteDebugPixel(sunDebug, pixel, lightingOptions.sunShadowDebugPayload);
        }
        return;
#endif
        // Never true, and unknown to the compiler: it would keep the first load's values instead of reading them again.
        surfacePixel += lightingOptions.sunOcclusion < 0.0f ? 1u : 0u;
    }
    lightingOptions.sunShadowKnown = true;
#endif
    GetFragmentInfoCanonicalSurface(surfacePixel, viewDirWS, positionVS, positionWS, GetRootScreenSpaceAOMode(), fragmentInfo);
    LightingOutput lightingOutput = (LightingOutput)0;
    if (FormSurfaceLoad(fragmentInfo, header, surface))
    {
        lightingOutput = lightFragmentSurface(fragmentInfo, surface, mainCamera, perFrameBuffer.activeEnvironmentIndex, lightingOptions);
    }
    else
    {
        // No closure to light (a pixel the header does not cover): only what it emits.
        lightingOutput.lighting = fragmentInfo.emissive;
        lightingOutput.shadowDebugPayload = uint2(DEBUG_SENTINEL, DEBUG_SENTINEL);
    }
    
    float3 lighting = lightingOutput.lighting;
    float3 stochasticLighting = 0.0f;
    if (DeferredShadowingMode() == SHADOWING_MODE_STOCHASTIC)
    {
        // Every analytic light, the sun included, sampled, traced and shaded by stochastic lighting (the loop above
        // skipped them).
        Texture2D<float4> stochasticDiffuse = ResourceDescriptorHeap[OptionalResourceDescriptorIndex(Builtin::StochasticLighting::Diffuse)];
        Texture2D<float4> stochasticSpecular = ResourceDescriptorHeap[OptionalResourceDescriptorIndex(Builtin::StochasticLighting::Specular)];
        stochasticLighting = stochasticDiffuse[pixel].rgb + stochasticSpecular[pixel].rgb;
        lighting += stochasticLighting;
    }

#if FORM_SURFACE_SUBSURFACE_ANY
    // OP10.8: the screen-space subsurface's split (its pass runs after this one).
    [branch]
    if (SS_SUBSURFACE_IRRADIANCE_UAV != 0xFFFFFFFFu && (header & MATERIALS_HEADER_SUBSURFACE) != 0u)
    {
        float3 diffuse = lightingOutput.diffuse;
        if (DeferredShadowingMode() == SHADOWING_MODE_STOCHASTIC)
        {
            Texture2D<float4> stochasticDiffuse = ResourceDescriptorHeap[OptionalResourceDescriptorIndex(Builtin::StochasticLighting::Diffuse)];
            diffuse += stochasticDiffuse[pixel].rgb;
        }
        lighting += DeferredScreenSpaceSubsurface(pixel, header, surface, fragmentInfo, mainCamera, diffuse);
    }
#endif

    RWTexture2D<float4> hdrTarget = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::Color::HDRColorTarget)];
    
    // Always write lighting to HDR target
    hdrTarget[pixel] = float4(lighting, 1.0);

    // Write debug payload for lighting-derived modes
    if (perFrameBuffer.outputType != OUTPUT_COLOR) {
        RWTexture2D<uint2> debugVisTex = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::DebugVisualization)];
        uint2 payload = uint2(DEBUG_SENTINEL, DEBUG_SENTINEL);
        switch (perFrameBuffer.outputType) {
            case OUTPUT_AO:
                payload = PackDebugFloat3(fragmentInfo.diffuseAmbientOcclusion.xxx);
                break;
            case OUTPUT_BENT_NORMAL:
                payload = PackDebugFloat3(fragmentInfo.bentNormalWS * 0.5f + 0.5f);
                break;
            case OUTPUT_STOCHASTIC_LIGHTING:
                payload = PackDebugFloat3(stochasticLighting / (1.0f + stochasticLighting));
                break;
            case OUTPUT_STOCHASTIC_LIGHTING_LOG:
                payload = PackDebugFloat3(saturate(log2(1.0f + 16.0f * max(stochasticLighting, 0.0f)) / 12.0f));
                break;
            case OUTPUT_DEPTH: {
                float scaledDepth = abs(linearZ) * 0.1;
                payload = PackDebugFloat3(scaledDepth.xxx);
                break;
            }
#if defined(PSO_IMAGE_BASED_LIGHTING)
            case OUTPUT_DIFFUSE_IBL:
                payload = PackDebugFloat3(lightingOutput.diffuseIBL.rgb);
                break;
            case OUTPUT_SPECULAR_IBL:
                payload = PackDebugFloat3(lightingOutput.specularIBL.rgb);
                break;
#endif
#if defined(PSO_CLUSTERED_LIGHTING)
            case OUTPUT_LIGHT_CLUSTER_ID:
                payload = PackDebugUint(lightingOutput.clusterIndex);
                break;
            case OUTPUT_LIGHT_CLUSTER_LIGHT_COUNT:
                payload = PackDebugUint(lightingOutput.clusterLightCount);
                break;
#endif
            case OUTPUT_VSM_PREFERRED_CLIPMAP:
            case OUTPUT_VSM_SAMPLED_CLIPMAP:
            case OUTPUT_VSM_PAGE_STATE:
            case OUTPUT_VSM_PHYSICAL_PAGE:
            case OUTPUT_VSM_RERENDERED_THIS_FRAME:
            case OUTPUT_VSM_CACHED_BASIS_CORRECTION:
            case OUTPUT_VSM_PAGE_LOCAL_TEXEL:
            case OUTPUT_VSM_DEPTH_MARGIN:
            case OUTPUT_VSM_CLIP_COMPARISON:
            case OUTPUT_VSM_CLIP_GRID_OFFSET:
            case OUTPUT_VSM_TRACE_FOOTPRINT:
                payload = lightingOutput.shadowDebugPayload;
                break;
            default:
                DeferredWriteMaterialDebugView(pixel);
                break;
        }
        if (payload.x != DEBUG_SENTINEL) {
            WriteDebugPixel(debugVisTex, pixel, payload);
        }
    }
}
