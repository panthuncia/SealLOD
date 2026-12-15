#ifndef HOST_TERRAIN_MATERIAL_NODES_HLSLI
#define HOST_TERRAIN_MATERIAL_NODES_HLSLI

// The terrain's surface nodes (Materials_Overhaul_Plan.md OP7.2, OD28; OP8.2), as the terrain module declares them in its
// provider library (Plugins/Terrain/shaders/terrain_providers.mtlx, which names this file under TerrainHost/): BasicRenderer's
// implementations, which the terrain graph's custom nodes bind (MaterialDescriptionGraph.cpp BuildTerrainMaterialGraph; the
// library is registered by BrTerrain.cpp RegisterBrTerrainProviders):
//   ND_terrain_surface    TerrainSurfaceNode    one Slab with the dominant layer's glint (brshape slab+glint)
//   ND_terrain_height     TerrainHeightNode     the blended layer height (blend.height), sampled on its own
//   ND_terrain_occlusion  TerrainOcclusionNode  the layers' ambient occlusion (br_material's occlusion)
// Each takes the world position with its screen gradients (passthrough), the shading normal (Nworld), vertex colour 0 and, as
// instance values, the terrain set and TerrainEvaluateSurface's sample flags (TERRAIN_SAMPLE_*). The surface is the terrain
// module's terrain.sample (TerrainEvaluateSurface: the RVT's pages where resident, the direct layer evaluation where not),
// evaluated once per sample and shared by the surface and occlusion nodes. What they read is the library's resource set
// terrain.sampling (terrain::SamplingInterfaceResources), which the passes running them declare (BrProviderResources.h).
//
// Why the host implements them: the terrain module names no materials type (its boundary audit, OD29), and the host's part of
// the evaluation is CLod's and BasicRenderer's: on a raster pixel the position gradients come from the terrain's tangent plane
// through the pixel's neighbours' camera rays (not the triangle's, which jump at CLod's cluster seams); a Reyes patch blends in
// a coarser RVT normal by CLod's Reyes settings; CLod's normal spread widens the roughness. The adapter keeps those, and turns the
// TerrainSurface into a closure. Where the evaluation is a pixel of the program's bin it also writes the terrain and RVT debug
// views (canonicalSurfaceDebug.hlsli) under a debug output type, and gives the pixel's record its per-pixel flags
// (materials_surface.hlsli g_brSurfaceIdentityFlags). The RVT's feedback and telemetry are the module's, inside
// TerrainEvaluateSurface (telemetry under TERRAIN_RVT_TELEMETRY: the bins' kMaterialProgramHostRvtTelemetry dimension).
//
// Points (materials_program_host.hlsli, Points): the terrain program's displacement slice reads the height node at a Reyes
// micro-triangle's corners (OP7.3). The three corners of a patch share one RVT clip level, chosen from the largest of their
// stable footprints, so that an edge point gets the same height in every patch that touches it: at a corner the node samples
// the patch's three heights together (the host's point patch, MaterialsHostPointPatch*) and returns the corner's. The
// view-independent form (no footprint) reads the direct terrain height. A point host (MATERIALS_HOST_POINT_ONLY, CLod's dicing
// passes) has no surface: its surface and occlusion nodes return the defaults. Raster samples (MATERIALS_HOST_RASTER_SAMPLE)
// have no terrain: the terrain program has no coverage slice, so their passes never call these.

#if defined(MATERIALS_HOST_RASTER_SAMPLE)

bool TerrainSurfaceNode(MaterialsHostSample s, float3 position, float3 positionDx, float3 positionDy, float3 normal, float3 color,
    int terrainSet, int sampleFlags, out MaterialsClosure c)
{
    c = MaterialsDefaultClosure();
    return false;
}

void TerrainHeightNode(MaterialsHostSample s, float3 position, float3 positionDx, float3 positionDy, float3 normal, float3 color,
    int terrainSet, int sampleFlags, out float height)
{
    height = 0.0f;
}

void TerrainOcclusionNode(MaterialsHostSample s, float3 position, float3 positionDx, float3 positionDy, float3 normal, float3 color,
    int terrainSet, int sampleFlags, out float occlusion)
{
    occlusion = 1.0f;
}

#else

#include "include/materials/terrainMaterial.hlsli"

// The heights of the point patch's corners, sampled together at its first corner (the host evaluates the corners in order).
static float3 g_brTerrainPatchHeights = 0.0f.xxx;

// terrain.height: the blended layer height the geometric displacement reads (the RVT's height pages where resident, else
// direct), at the sample's footprint; at a corner of a point patch, the patch's (see Points above).
void TerrainHeightNode(MaterialsHostSample s, float3 position, float3 positionDx, float3 positionDy, float3 normal, float3 color,
    int terrainSet, int sampleFlags, out float height)
{
    const uint corner = g_materialsHostPointPatchCorner;
    if (corner >= MATERIALS_HOST_NO_POINT_PATCH)
    {
        height = TerrainSampleGeometricHeightRvtOnlyOrDirectFallback(uint(terrainSet), position, positionDx, positionDy);
        return;
    }
    if (!g_materialsHostPointPatchFootprint)
    {
        height = TerrainSampleGeometricHeightDirect(uint(terrainSet), position);
        return;
    }
    if (corner == 0u)
    {
        float height0;
        float height1;
        float height2;
        TerrainSampleGeometricHeightRvtOnlyOrDirectFallback3(uint(terrainSet),
            g_materialsHostPointPatchPosition[0], g_materialsHostPointPatchPosition[1], g_materialsHostPointPatchPosition[2],
            g_materialsHostPointPatchDx[0], g_materialsHostPointPatchDy[0],
            g_materialsHostPointPatchDx[1], g_materialsHostPointPatchDy[1],
            g_materialsHostPointPatchDx[2], g_materialsHostPointPatchDy[2],
            height0, height1, height2);
        g_brTerrainPatchHeights = float3(height0, height1, height2);
    }
    height = g_brTerrainPatchHeights[corner];
}

#if defined(MATERIALS_HOST_POINT_ONLY)

bool TerrainSurfaceNode(MaterialsHostSample s, float3 position, float3 positionDx, float3 positionDy, float3 normal, float3 color,
    int terrainSet, int sampleFlags, out MaterialsClosure c)
{
    c = MaterialsDefaultClosure();
    return false;
}

void TerrainOcclusionNode(MaterialsHostSample s, float3 position, float3 positionDx, float3 positionDy, float3 normal, float3 color,
    int terrainSet, int sampleFlags, out float occlusion)
{
    occlusion = 1.0f;
}

#else

#include "include/clodHostScene.hlsli"
#include "include/materials/clodResolveTerrainDerivatives.hlsli"
#include "include/materials/clodNormalSpreadApply.hlsli"
// A program bin's pixel (not a ray hit, not the path tracer) in the bin's debug variant (BR_MATERIALS_HOST_DEBUG_VIEWS: the
// evaluation's kMaterialProgramHostDebugViews dimension under a debug output type): the debug views. The colour output's
// variant compiles them out, as the terrain evaluation's colour-only variant did.
#if defined(MATERIALS_EVALUATE_PROGRAM) && !defined(PSO_CLOD_RAY_HIT) && defined(BR_MATERIALS_HOST_DEBUG_VIEWS)
#define BR_TERRAIN_NODE_PIXEL 1
#include "include/canonicalSurfaceDebug.hlsli"
#endif

// The sample's terrain surface, evaluated by the first of the nodes to run and kept for the others (by position and set).
static bool g_brTerrainNodeValid = false;
static uint4 g_brTerrainNodeKey = 0u.xxxx;
static TerrainSurface g_brTerrainNodeSurface;

TerrainSurface BrTerrainNodeSurface(MaterialsHostSample s, float3 position, float3 positionDx, float3 positionDy, float3 normal,
    float3 color, int terrainSet, int sampleFlags)
{
    const uint4 key = uint4(asuint(position), uint(terrainSet));
    if (g_brTerrainNodeValid && all(key == g_brTerrainNodeKey))
    {
        return g_brTerrainNodeSurface;
    }

    float3 dpdx = positionDx;
    float3 dpdy = positionDy;
#if !defined(PSO_CLOD_REYES_PATCH) && !defined(CLOD_RESOLVE_RAY_HIT)
    // A raster pixel: the tangent plane's gradients (a ray hit's camera ray is not this ray; a Reyes patch keeps its own).
    {
        ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
        StructuredBuffer<ClodCamera> cameras = ClodHostCameras();
        const ClodCamera cam = cameras[perFrame.mainCameraIndex];
        float3 planeDpdx;
        float3 planeDpdy;
        if (CLodResolveEstimateTerrainTangentPlaneDerivatives(cam, s.geo.pixel, s.geo.winSize, position, normal, planeDpdx, planeDpdy))
        {
            dpdx = planeDpdx;
            dpdy = planeDpdy;
        }
    }
#endif

    TerrainSurface surface = BrTerrainSurfaceEmpty();
    TerrainEvaluateSurface(uint(sampleFlags), uint(terrainSet), position, dpdx, dpdy, normal, color, surface);

#if defined(PSO_CLOD_REYES_PATCH)
    // A Reyes patch shading with its micro-triangle's normal (CLod's object normal map blend below 1) blends in the RVT's normal
    // at a coarser mip.
    if (saturate(asfloat(VISBUF_REYES_OBJECT_NORMAL_MAP_BLEND_AS_UINT)) < 0.999f)
    {
        const float reyesTerrainNormalBlend = saturate(asfloat(MATERIALS_HOST_REYES_TERRAIN_NORMAL_BLEND_AS_UINT));
        if (reyesTerrainNormalBlend > 1.0e-4f)
        {
            float3 lowFrequencyTerrainNormalTS;
            float3 lowFrequencyTerrainNormalWS;
            TerrainRvtMaterialSample rvtBaseSample = (TerrainRvtMaterialSample)0;
            rvtBaseSample.fallbackReason = surface.rvtFallbackReason;
            rvtBaseSample.requestedMip = surface.rvtRequestedMip;
            rvtBaseSample.local = surface.rvtLocal;
            rvtBaseSample.terrainClipCount = surface.rvtTerrainClipCount;
            if (TerrainRvtTrySampleNormalBiasedFromMaterialSample(uint(terrainSet), rvtBaseSample, s.geo.interpolatedNormalWS,
                MATERIALS_HOST_REYES_TERRAIN_NORMAL_MIP_BIAS, lowFrequencyTerrainNormalTS, lowFrequencyTerrainNormalWS))
            {
                const float highFrequencyNormalLengthSq = dot(surface.normalWS, surface.normalWS);
                const float3 highFrequencyTerrainNormalWS = highFrequencyNormalLengthSq > 1.0e-8f
                    ? surface.normalWS * rsqrt(highFrequencyNormalLengthSq)
                    : normal;
                surface.normalWS = normalize(lerp(highFrequencyTerrainNormalWS, lowFrequencyTerrainNormalWS, reyesTerrainNormalBlend));
            }
        }
    }
#endif

    // A coarse cluster's normal spread widens the roughness (clodNormalSpread.hlsli). Terrain has no coat.
    float noCoatRoughness = 0.0f;
    CLodApplyNormalSpread(s.geo, surface.roughness, surface.metallic, noCoatRoughness);

#if defined(HOST_MATERIALS_SURFACE_HLSLI)
    // The record's per-pixel flags: the glint (bit 12) and the metallic workflow (bit 8), as the terrain's surface has them.
    g_brSurfaceIdentityFlags |= (surface.glintEnabled != 0u ? (1u << 12u) : 0u) | (surface.metallic > 0.0f ? (1u << 8u) : 0u);
#endif
#if defined(BR_TERRAIN_NODE_PIXEL)
    {
        ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
        [branch]
        if (perFrame.outputType != OUTPUT_COLOR)
        {
            BrTerrainWriteSurfaceDebugPixel(s.geo.pixel, perFrame.outputType, s.geo, surface);
        }
    }
#endif

    g_brTerrainNodeValid = true;
    g_brTerrainNodeKey = key;
    g_brTerrainNodeSurface = surface;
    return surface;
}

// terrain.surface: the terrain's closure 0, the slab's base layer with the OpenPBR defaults (BrTerrainSlabBase), with the
// dominant glint layer's glint at its UV footprint (D3D texture space: MATERIALS_CLOSURE_GLINT_COORD_TEXTURE).
bool TerrainSurfaceNode(MaterialsHostSample s, float3 position, float3 positionDx, float3 positionDy, float3 normal, float3 color,
    int terrainSet, int sampleFlags, out MaterialsClosure c)
{
    const TerrainSurface surface = BrTerrainNodeSurface(s, position, positionDx, positionDy, normal, color, terrainSet, sampleFlags);
    const SlabMaterialBase base = BrTerrainSlabBase(surface);
    c = MaterialsDefaultClosure();
    c.diffuseAlbedo = base.diffuseAlbedo;
    c.f0 = base.f0;
    c.f90 = saturate(base.f0 * 50.0f); // MaterialsF90FromF0
    c.roughness = saturate(surface.roughness);
    c.diffuseRoughness = base.diffuseRoughness;
    c.normal = normalize(surface.normalWS);
    c.emission = surface.emissive;
    if (surface.glintEnabled != 0u)
    {
        c.flags |= MATERIALS_CLOSURE_GLINT | MATERIALS_CLOSURE_GLINT_COORD | MATERIALS_CLOSURE_GLINT_COORD_TEXTURE;
        c.glint = float4(surface.glintDensity, surface.glintMicroRoughness, surface.glintFilterWidth, 0.0f);
        c.glintUv = surface.glintUv;
        c.glintGrad = float4(surface.glintDUVdx, surface.glintDUVdy);
    }
    return true;
}

// The terrain's ambient occlusion, which the old evaluation stored with the surface.
void TerrainOcclusionNode(MaterialsHostSample s, float3 position, float3 positionDx, float3 positionDy, float3 normal, float3 color,
    int terrainSet, int sampleFlags, out float occlusion)
{
    occlusion = saturate(BrTerrainNodeSurface(s, position, positionDx, positionDy, normal, color, terrainSet, sampleFlags).ambientOcclusion);
}

#endif // MATERIALS_HOST_POINT_ONLY

#endif // MATERIALS_HOST_RASTER_SAMPLE

#endif // HOST_TERRAIN_MATERIAL_NODES_HLSLI
