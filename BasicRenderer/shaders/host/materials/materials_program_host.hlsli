#ifndef HOST_MATERIALS_PROGRAM_HOST_HLSLI
#define HOST_MATERIALS_PROGRAM_HOST_HLSLI

// BasicRenderer's host for generated material programs (the interface MaterialsShaders/include/materialProgram.hlsli documents;
// docs/material/Materials_Program_Bins.md): a sample is a pixel of CLod's visibility buffer, fetched with world derivatives
// (MaterialsHostResolveProgramPixel). A program's host geometry variants (PSO_CLOD_REYES_PATCH, PSO_CLOD_VOXEL; OP5 stage 3f)
// are this host's fetch for Reyes patches and voxels with the same program; the program never sees the representation. Where a
// representation cannot supply an input the program requires, the host gives the documented fallback through the sample
// interface: voxels read their one UV for every set, offer no tangent frame (MaterialsHostInput reports T and B missing, so
// mx_normalmap returns the sample normal) and estimate position derivatives from their UV density; Reyes patches shade with the
// displaced micro-triangle's normal and offer the frame only while CLod's object normal map blend is above 0.
//
// The program data is the module's (MATERIALS_PROGRAM_STORAGE_MODULE: materialProgram.hlsli reads the module's program tables,
// which BasicRenderer's program table fills, Integrations/Materials/Programs/BrMaterialPrograms.h). A pass that runs programs
// declares the module's program host interface (materials.program.host, BrProgramHostInterface.h), which lists them. This
// host gives the sample's instance row, program and stable scene id (MaterialsHostStableSceneId), and asks for footprint
// feedback (MATERIALS_PROGRAM_FOOTPRINTS) and glints (MATERIALS_PROGRAM_GLINTS) where it has pixels.
//
// Inputs: positions, normals, the tangent frames of UV sets 0-3, UV sets 0-3 and vertex colour 0, by the FNV-1a 32 id of their
// name (SlabCore GeometricName), with screen gradients for positions and UVs. The view direction (Vworld, MaterialX
// viewdirection) is from the main camera (PerFrameBuffer.mainCameraIndex in the camera buffer) to the sample; where a ray hit
// is shaded (PSO_CLOD_RAY_HIT, the path tracer's PATH_TRACE_PROGRAM) it is the ray's direction (g_materialsHostRayDirection).
// Coverage at a ray keeps the camera's, so that a cutout's shadow and reflection have the shape the camera sees. Host-named
// renderer values (BrMaterialPrograms.cpp ContentProgramProviders): orgm.parallax_scale is PerFrameBuffer's object parallax height
// scale times the height fade at the sample's distance, 0 when parallax is off or past the fade's end; orgm.parallax_fade is the
// fade (the march's step cap follows it), as the fixed path's parallax computed them; orgm.displacement_scale and
// terrain.displacement_scale are PerFrameBuffer's object and terrain Reyes displacement scales. Time is PerFrameBuffer.materialTimeSeconds (seconds since
// start, wrapped at 16384 s); frame is PerFrameBuffer.frameIndex. Per-frame (material.*) records come from the program table
// by instance row; per-instance (instance.*) records by the object's stable scene id (its instance transform row's) and the program.
// A slot its record does not set reads the program's default. Field surfaces are not provided yet (the defaults apply).
//
// Glints (MATERIALS_PROGRAM_GLINTS): the glint lattice lies at the closure's glint_texcoord (stage 4g: orgm_openpbr_surface
// feeds the base colour's transformed UV set, or object triplanar's dominant-axis projection, as the fixed path's
// GetGlintUvSample and ObjectSurfaceProjection), in D3D texture space; a closure without one takes UV set 0
// (MaterialsHostDefaultGlintUv).
//
// Textures: a span entry whose descriptorIndex has MATERIALS_PROGRAM_PROCEDURAL_TEXTURE set names a procedural texture (the
// codegen tests' MaterialsTestTexel, by the file id in the low bits; samplerIndex holds the address modes, 4 bits per axis).
// Fixture documents name placeholder files, so in-app fixtures render through it and match the CPU reference. Any other entry
// is a bindless SRV and sampler, sampled with explicit gradients; a streamed texture's resident image is found by the entry's
// streaming id (MaterialsHostResolveTextureDescriptor below). Samples record no streaming feedback: the kernel reports one footprint per
// coordinate base (MATERIALS_PROGRAM_FOOTPRINTS), which the program table maps to the instance's textures; a texture handle from
// data (role MATERIALS_ROLE_DATA, OP9.2) is not one of them and reports per texture at its sample. An entry with MATERIALS_SPAN_SRGB_VIEW reads
// an sRGB view: the program skips its decode.
//
// The tangent frame: the cotangent frame of a UV set from the screen derivatives, as the variant evaluation built it
// (the deleted fixed path's cotangent_frame_from_derivs), whether or not the mesh has tangents. MaterialX orients it: T along +u,
// B along MaterialX's +v, which is -v in D3D texture space (so an OpenGL-convention normal map reads as stored).
//
// Points (OP5 stage 4c2): a sample can be a point with no screen footprint, a Reyes micro-triangle's corner, where a program's
// displacement is evaluated (MaterialsHostMakePoint; clodProgramDisplacement.hlsli). A point has its position, its normal and
// the one UV set displacement reads (pointUvSet), with zero gradients, so textures read their base mip. Every other input reads
// as missing (its default): other UV sets, vertex colour, the tangent frames, per-instance records. A texture role with no
// texture marks the evaluation (g_materialsHostPointMissingTexture), and the caller displaces by 0, as the fixed path does
// without a height map. With MATERIALS_HOST_POINT_ONLY (CLod's dicing passes) the host has only points: it needs nothing of
// CLod's visibility fetch.
//
// Raster samples (MATERIALS_HOST_RASTER_SAMPLE; Materials_Overhaul_Plan.md OP6.3b): a programmable coverage's raster buckets
// (clodHostRasterMaterial.hlsli, BR_MATERIALS_COVERAGE_PROGRAM) evaluate the program's coverage at a rasterizer's sample, CLod's
// raster sample (CLodShaders/include/clodRasterSample.hlsli), which holds only what the bucket asked for (the program's coverage
// requirements, BrMaterialPrograms.cpp). The sample's model-space position goes to world space through the instance's model;
// its UV sets carry their screen gradients (the pixel shader's derivatives, or the software rasterizer's steps). A coverage
// that reads a normal or a tangent frame asks for the interpolated vertex normal (CLOD_RASTER_SAMPLE_NORMAL, turned toward the
// rasterized side as a two-sided shading turns it), and the tangent frame is the cotangent frame the shading builds from it and
// the position and UV gradients; one that reads vertex colour asks for the colour stream (CLOD_RASTER_SAMPLE_COLOR). The
// geometric normal from the position gradients, toward the camera, stands in only where the sample has no vertex normal.
// Coverage reports no footprints and has no glints.

#if defined(MATERIALS_HOST_RASTER_SAMPLE) && defined(MATERIALS_HOST_POINT_ONLY)
#error materials_program_host.hlsli: a raster sample host is not a point host
#endif

#if defined(PSO_CLOD_RAY_HIT)
// A program's ray hit variant (stage 7): CLod's fetch takes the hit's cluster and transform from these, set per sample by
// MaterialsProgramFetch (materials_program_pixel.hlsli), as the path tracer's hits do.
#define CLOD_RESOLVE_RAY_HIT 1
static uint4 g_clodRtPackedCluster;
static uint g_clodRtHitTransformIndex = 0xFFFFFFFFu;
static float2 g_clodRtBarycentrics;
static float g_clodRtConeWidth;
#endif
#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "include/utilities.hlsli"
#if defined(MATERIALS_HOST_RASTER_SAMPLE)
#include "CLodShaders/include/clodScene.hlsli"
#include "CLodShaders/include/clodRasterSample.hlsli"
#include "CLodHost/clod_material.hlsli"
#elif !defined(MATERIALS_HOST_POINT_ONLY)
#include "PerPassRootConstants/visUtilRootConstants.h"
#include "CLodShaders/include/clodFetch.hlsli"
#include "CLodHost/clod_material.hlsli"
#endif
#include "include/materialTextureStreaming.hlsli"
#include "MaterialsShaders/include/materialInputIds.hlsli"
#include "MaterialsHost/materials_program_binding.hlsli"

#define MATERIALS_PROGRAM_STORAGE_MODULE 1
#if !defined(MATERIALS_HOST_POINT_ONLY) && !defined(MATERIALS_HOST_RASTER_SAMPLE)
#define MATERIALS_PROGRAM_FOOTPRINTS 1
#define MATERIALS_PROGRAM_GLINTS 1
#endif

#define MATERIALS_PROGRAM_PROCEDURAL_TEXTURE 0x80000000u

// A span entry's texture: its streamed resident image when it has one, else its descriptor (BasicRenderer's texture streaming,
// include/materialTextureStreaming.hlsli). Readers declare Builtin::Material::TextureStreamingMetadataBuffer.
uint MaterialsHostResolveTextureDescriptor(uint descriptor, uint streamingId)
{
    return ResolveMaterialTextureDescriptor(descriptor, streamingId);
}
// MaterialsHostSample.pointUvSet of a sample that is not a point.
#define MATERIALS_HOST_NOT_POINT 0xFFFFFFFFu

// Set when a point's evaluation sampled a texture role with no texture (see Points above).
static bool g_materialsHostPointMissingTexture = false;

// A point's patch (OP7.3): the three corners a Reyes micro-triangle displaces together. The caller sets it before it evaluates
// the corners, in order from corner 0, names the corner before each evaluation and clears it after
// (clodProgramDisplacement.hlsli ClodProgramBeginPatch, ClodProgramPatchCorner, ClodProgramEndPatch). A host node whose value
// at a corner depends on the patch reads it (the terrain's height, which samples the three corners at one level at corner 0:
// TerrainHost/terrain_material_nodes.hlsli); the program's inputs do not. Footprint: each corner's stable footprint, one pixel
// along the view's axes at the corner's depth; absent in the view-independent form.
#define MATERIALS_HOST_NO_POINT_PATCH 3u
static uint g_materialsHostPointPatchCorner = MATERIALS_HOST_NO_POINT_PATCH;
static bool g_materialsHostPointPatchFootprint = false;
static float3 g_materialsHostPointPatchPosition[3];
static float3 g_materialsHostPointPatchDx[3];
static float3 g_materialsHostPointPatchDy[3];

#if (defined(PSO_CLOD_RAY_HIT) || defined(PATH_TRACE_PROGRAM)) && !defined(MATERIALS_HOST_RASTER_SAMPLE) && !defined(MATERIALS_HOST_POINT_ONLY)
#define MATERIALS_HOST_SHADES_RAY_HIT 1
// The unit direction of the ray whose hit is shaded, away from its origin. The hit's fetch sets it before the evaluation
// (MaterialsProgramFetch in materials_program_pixel.hlsli, PathTraceEvaluateProgram in pathTracingProgram.hlsli).
static float3 g_materialsHostRayDirection = float3(0.0f, 0.0f, 0.0f);
#endif

#if defined(MATERIALS_HOST_RASTER_SAMPLE)
// The main camera's position (MaterialsProgramCameraPosition below), for the raster sample's normal.
float3 MaterialsProgramCameraPositionForRaster()
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    StructuredBuffer<Camera> cameras = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::CameraBuffer)];
    return cameras[perFrame.mainCameraIndex].positionWorldSpace.xyz;
}
#endif

// A UV set's value and screen gradients.
struct MaterialsHostUv
{
    float2 uv;
    float2 dUVdx;
    float2 dUVdy;
};

#if defined(MATERIALS_HOST_POINT_ONLY)
struct MaterialsHostPointObject
{
    row_major float4x4 model;
};

// What a point has of a sample's geometry: the fields the inputs below read, with zero gradients.
struct MaterialsHostPointGeometry
{
    float3 posOS;
    float3 dpdxOS;
    float3 dpdyOS;
    float3 positionWS;
    float3 dpdxWS;
    float3 dpdyWS;
    float3 normalOS;
    float3 normalWS;
    float4 vertexColor;
    MaterialsHostPointObject obj;
};

struct MaterialsHostSample
{
    MaterialsHostPointGeometry geo;
    uint instanceRow; // the program table's instance row (Materials::Programs::Rows)
    uint program;     // the instance row's program (per-instance records are keyed by it)
    uint pointUvSet;  // the UV set a point has (MATERIALS_HOST_NOT_POINT: not a point)
    float2 pointUv;   // its value, D3D texture space
};

struct MaterialsHostKernelInput
{
    uint instanceRow;
};

MaterialsHostSample MaterialsHostFetch(MaterialsHostKernelInput input, MaterialsInstanceRow row, uint requirements)
{
    MaterialsHostSample s = (MaterialsHostSample)0;
    s.instanceRow = input.instanceRow;
    s.program = row.program;
    s.pointUvSet = 0u;
    return s;
}
#elif defined(MATERIALS_HOST_RASTER_SAMPLE)
struct MaterialsHostRasterObject
{
    row_major float4x4 model;
};

// What a raster sample has of a sample's geometry (see Raster samples above): the fields the inputs below read.
struct MaterialsHostRasterGeometry
{
    float3 posOS;
    float3 dpdxOS;
    float3 dpdyOS;
    float3 positionWS;
    float3 dpdxWS;
    float3 dpdyWS;
    float3 normalOS;
    float3 normalWS;
    float4 vertexColor;
    bool hasNormal; // the position and its gradients were asked for, so the geometric normal is known
    MaterialsHostRasterObject obj;
    uint instanceTransformIndex;
    MaterialsHostUv uvSets[CLOD_RASTER_SAMPLE_MAX_UV_SETS];
};

struct MaterialsHostSample
{
    MaterialsHostRasterGeometry geo;
    uint instanceRow; // the program table's instance row (Materials::Programs::Rows)
    uint program;     // the instance row's program (per-instance records are keyed by it)
    uint pointUvSet;  // MATERIALS_HOST_NOT_POINT
    float2 pointUv;
};

struct MaterialsHostKernelInput
{
    MaterialsHostRasterGeometry geo;
    uint instanceRow;
};

MaterialsHostSample MaterialsHostFetch(MaterialsHostKernelInput input, MaterialsInstanceRow row, uint requirements)
{
    MaterialsHostSample s;
    s.geo = input.geo;
    s.instanceRow = input.instanceRow;
    s.program = row.program;
    s.pointUvSet = MATERIALS_HOST_NOT_POINT;
    s.pointUv = 0.0f.xx;
    return s;
}

// The program's view of a rasterizer's sample (see Raster samples above), from the sample's gradients: the software rasterizer
// fills them, and the hardware rasterizer's hook (ClodHostRasterCoverage) fills them from its derivatives first.
MaterialsHostRasterGeometry MaterialsHostRasterGeometryFromSample(CLodRasterSample sample)
{
    MaterialsHostRasterGeometry geo = (MaterialsHostRasterGeometry)0;
    geo.vertexColor = 1.0f.xxxx;
    [unroll]
    for (uint set = 0u; set < CLOD_RASTER_SAMPLE_MAX_UV_SETS; ++set)
    {
        geo.uvSets[set].uv = sample.uvSets[set];
        geo.uvSets[set].dUVdx = sample.uvSetsDx[set];
        geo.uvSets[set].dUVdy = sample.uvSetsDy[set];
    }
#if CLOD_RASTER_SAMPLE_WANTS(CLOD_RASTER_SAMPLE_INSTANCE)
    geo.instanceTransformIndex = ClodHostLoadDrawRecord(sample.drawRecordIndex).instanceTransformIndex;
    geo.obj.model = ClodComposeAssemblyModel(geo.instanceTransformIndex, sample.assemblyTransformIndex);
#else
    geo.obj.model = float4x4(1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f);
#endif
#if CLOD_RASTER_SAMPLE_WANTS(CLOD_RASTER_SAMPLE_COLOR)
    geo.vertexColor = sample.color;
#endif
#if CLOD_RASTER_SAMPLE_WANTS(CLOD_RASTER_SAMPLE_POSITION)
    geo.posOS = sample.position;
    geo.dpdxOS = sample.positionDx;
    geo.dpdyOS = sample.positionDy;
    geo.positionWS = mul(float4(geo.posOS, 1.0f), geo.obj.model).xyz;
    geo.dpdxWS = mul(geo.dpdxOS, (float3x3)geo.obj.model);
    geo.dpdyWS = mul(geo.dpdyOS, (float3x3)geo.obj.model);
    const float3 n = cross(geo.dpdyWS, geo.dpdxWS);
    geo.hasNormal = dot(n, n) > 1.0e-30f;
    if (geo.hasNormal)
    {
        geo.normalWS = normalize(n);
        if (dot(geo.normalWS, MaterialsProgramCameraPositionForRaster() - geo.positionWS) < 0.0f)
        {
            geo.normalWS = -geo.normalWS;
        }
        geo.normalOS = normalize(mul((float3x3)geo.obj.model, geo.normalWS));
    }
#endif
#if CLOD_RASTER_SAMPLE_WANTS(CLOD_RASTER_SAMPLE_NORMAL)
    if (dot(sample.normal, sample.normal) > 0.0f)
    {
        // The vertex normal to world space through the model's inverse transpose (its cofactors; row vectors), as the shading
        // fetch transforms it.
        const float3x3 m = (float3x3)geo.obj.model;
        const float3x3 cofactors = float3x3(cross(m[1], m[2]), cross(m[2], m[0]), cross(m[0], m[1]));
        const float det = dot(m[0], cofactors[0]);
        geo.normalOS = sample.normal;
        geo.normalWS = normalize(mul(sample.normal, cofactors) * (det < 0.0f ? -1.0f : 1.0f));
        geo.hasNormal = true;
    }
#endif
    return geo;
}
#else
// One UV set of a fetched sample, D3D texture space, with its screen gradients. A voxel has one UV, which every set reads.
MaterialsHostUv MaterialsHostReadUvSet(ClodGeometrySample geo, uint uvSet)
{
#if defined(PSO_CLOD_VOXEL)
    const ClodUvSample uv = geo.voxelUv;
#else
    const ClodUvSample uv = ClodFetchAttributeSet(geo, uvSet);
#endif
    MaterialsHostUv result;
    result.uv = uv.uv;
    result.dUVdx = uv.dUVdx;
    result.dUVdy = uv.dUVdy;
    return result;
}

struct MaterialsHostSample
{
    ClodGeometrySample geo;
    uint instanceRow; // the program table's instance row (Materials::Programs::Rows)
    uint program;     // the instance row's program (per-instance records are keyed by it)
    uint pointUvSet;  // the UV set a point has (MATERIALS_HOST_NOT_POINT: not a point)
    float2 pointUv;   // its value, D3D texture space
    MaterialsHostUv uv0; // UV set 0, decoded once (MaterialsHostReadUvSet); not a point's
};

struct MaterialsHostKernelInput
{
    ClodGeometrySample geo;
    uint instanceRow;
};

MaterialsHostSample MaterialsHostFetch(MaterialsHostKernelInput input, MaterialsInstanceRow row, uint requirements)
{
    MaterialsHostSample s;
    s.geo = input.geo;
    s.instanceRow = input.instanceRow;
    s.program = row.program;
    s.pointUvSet = MATERIALS_HOST_NOT_POINT;
    s.pointUv = 0.0f.xx;
    // One decode for the coordinate, the tangent frame and the footprint, which each read it. A program that reads no UV set 0
    // leaves it out: the reads are dead code.
    s.uv0 = MaterialsHostReadUvSet(s.geo, 0u);
    return s;
}

// A two-sided program (twoSided: MATERIAL_PROGRAM::kTwoSided) seen from behind shades the side facing the viewer: the
// interpolated normals turn over, and with them the cotangent frames built from them, so a normal map's result turns over too
// (the fixed resolve's VISUTIL_DOUBLE_SIDED_GBUFFER_RESOLVE; docs/material/Materials_Cutover.md stage 5b). backFacing is
// the caller's: the derivatives' winding for a raster pixel, the hit's face for a ray, both for the blended forward bucket.
void MaterialsHostTwoSidedFlip(inout ClodGeometrySample geo, uint twoSided, bool backFacing)
{
    if (twoSided != 0u && backFacing)
    {
        geo.normalWS = -geo.normalWS;
        geo.normalOS = -geo.normalOS;
    }
}
#endif

// A point (see Points above): object-space position and normal (normalized), the world position, the object's model matrix
// (row vectors), and the UV set displacement reads with its value. The world normal is the object normal through the model's
// upper 3x3, normalized. In the full host the point's sample starts from base, a fetched sample of the same surface, for what a
// point does not override (it reads none of base's UVs, frames or derivatives).
// A raster sample host makes no points.
#if !defined(MATERIALS_HOST_RASTER_SAMPLE)
#if defined(MATERIALS_HOST_POINT_ONLY)
MaterialsHostSample MaterialsHostMakePoint(uint instanceRow, uint program, float3 posOS, float3 normalOS, float3 positionWS,
    row_major float4x4 model, uint uvSet, float2 uv)
{
    MaterialsHostSample s = (MaterialsHostSample)0;
    s.geo.obj.model = model;
#else
MaterialsHostSample MaterialsHostMakePoint(ClodGeometrySample base, uint instanceRow, uint program, float3 posOS, float3 normalOS,
    float3 positionWS, uint uvSet, float2 uv)
{
    MaterialsHostSample s;
    s.geo = base;
    s.uv0 = (MaterialsHostUv)0;
#endif
    s.geo.posOS = posOS;
    s.geo.dpdxOS = 0.0f.xxx;
    s.geo.dpdyOS = 0.0f.xxx;
    s.geo.positionWS = positionWS;
    s.geo.dpdxWS = 0.0f.xxx;
    s.geo.dpdyWS = 0.0f.xxx;
    s.geo.normalOS = normalOS;
    s.geo.normalWS = normalize(mul(normalOS, (float3x3)s.geo.obj.model));
    s.geo.vertexColor = 0.0f.xxxx;
    s.instanceRow = instanceRow;
    s.program = program;
    s.pointUvSet = uvSet;
    s.pointUv = uv;
    return s;
}
#endif

// The sample's instance row and program, and its object's stable scene id from its instance transform row, which every fetch
// fills (vis keys, path hits: the path tracer's closest hit, pathTracingProgram.hlsli). CLod's ClodFetchStableSceneId reads the
// same row but is compiled only with the vis key entry points, not into path hits. A point has none.
bool MaterialsHostStableSceneId(MaterialsHostSample s, out uint instanceRow, out uint program, out uint2 stableSceneId)
{
    instanceRow = s.instanceRow;
    program = s.program;
    stableSceneId = uint2(0u, 0u);
#if defined(MATERIALS_HOST_RASTER_SAMPLE) && !CLOD_RASTER_SAMPLE_WANTS(CLOD_RASTER_SAMPLE_INSTANCE)
    // A raster sample without its instance (BrCoverageRasterSampleRequirements asks for it when the coverage reads one).
    return false;
#elif !defined(MATERIALS_HOST_POINT_ONLY)
    if (s.pointUvSet == MATERIALS_HOST_NOT_POINT)
    {
        const ClodInstanceTransform transform = ClodHostLoadInstanceTransform(s.geo.instanceTransformIndex);
        stableSceneId = uint2(transform.stableSceneIdLo, transform.stableSceneIdHi);
        return true;
    }
#endif
    return false;
}

// A UV set of the sample. A voxel has one UV (ClodFetchVoxel), which every set reads, as the variant resolve's single UV cache.
// A point has only its own set (MaterialsProgramHasUvSet).
bool MaterialsProgramHasUvSet(MaterialsHostSample s, uint uvSet)
{
    return s.pointUvSet == MATERIALS_HOST_NOT_POINT || s.pointUvSet == uvSet;
}

MaterialsHostUv MaterialsProgramUvSet(MaterialsHostSample s, uint uvSet)
{
    MaterialsHostUv result = (MaterialsHostUv)0;
    if (s.pointUvSet != MATERIALS_HOST_NOT_POINT)
    {
        result.uv = s.pointUv;
        return result;
    }
#if defined(MATERIALS_HOST_RASTER_SAMPLE)
    result = s.geo.uvSets[min(uvSet, CLOD_RASTER_SAMPLE_MAX_UV_SETS - 1u)];
#elif !defined(MATERIALS_HOST_POINT_ONLY)
    if (uvSet == 0u)
    {
        return s.uv0;
    }
    result = MaterialsHostReadUvSet(s.geo, uvSet);
#endif
    return result;
}

// Whether the tangent frame is offered, so normal maps apply. The variant resolve drops normal maps on voxels, and on Reyes
// patches while CLod's object normal map blend is 0 (they shade with the displaced micro-triangle's normal). Without a frame,
// mx_normalmap returns the sample's normal.
bool MaterialsProgramTangentFrameOffered(MaterialsHostSample s)
{
    if (s.pointUvSet != MATERIALS_HOST_NOT_POINT)
    {
        return false;
    }
#if defined(MATERIALS_HOST_RASTER_SAMPLE)
    // The cotangent frame needs the vertex normal and the position's gradients (the coverage asked for both).
    return CLOD_RASTER_SAMPLE_WANTS(CLOD_RASTER_SAMPLE_NORMAL) && CLOD_RASTER_SAMPLE_WANTS(CLOD_RASTER_SAMPLE_POSITION) && s.geo.hasNormal;
#elif defined(PSO_CLOD_VOXEL) || defined(MATERIALS_HOST_POINT_ONLY)
    return false;
#elif defined(PSO_CLOD_REYES_PATCH)
    return saturate(asfloat(VISBUF_REYES_OBJECT_NORMAL_MAP_BLEND_AS_UINT)) > 1.0e-4f;
#else
    return true;
#endif
}

// The cotangent frame of a UV set (uv: MaterialsProgramUvSet's) in D3D texture space (T along +u, B along +v; scaled by the
// longer one's length); false when the UV set does not vary over the pixel. The gradients solve to T and B times the determinant
// below, whose sign follows the derivatives' winding about n (negative for raster's in a right-handed view), so it is divided out.
bool MaterialsProgramCotangentFrame(MaterialsHostSample s, MaterialsHostUv uv, out float3 t, out float3 b)
{
    const float3 n = normalize(s.geo.normalWS);
    const float3 dp2perp = cross(s.geo.dpdyWS, n);
    const float3 dp1perp = cross(n, s.geo.dpdxWS);
    t = dp2perp * uv.dUVdx.x + dp1perp * uv.dUVdy.x;
    b = dp2perp * uv.dUVdx.y + dp1perp * uv.dUVdy.y;
    const float m = max(dot(t, t), dot(b, b));
    if (!(m > 1.0e-30f))
    {
        return false;
    }
    const float invmax = dot(s.geo.dpdxWS, dp2perp) < 0.0f ? -rsqrt(m) : rsqrt(m);
    t *= invmax;
    b *= invmax;
    return true;
}

// Input name ids: MaterialsShaders/include/materialInputIds.hlsli (generated by SlabCore GenerateInputIdsHlsl) names the
// geometric inputs and space matrices; the host-owned providers BasicRenderer registers are named here (FNV-1a 32 of the
// name, SlabCore HlslInputId).
#define MATERIALS_PROGRAM_INPUT_BR_PARALLAX_SCALE 0x360cacebu
#define MATERIALS_PROGRAM_INPUT_BR_PARALLAX_FADE 0xbd80251du
#define MATERIALS_PROGRAM_INPUT_BR_DISPLACEMENT_SCALE 0xeb19c8efu
#define MATERIALS_PROGRAM_INPUT_TERRAIN_DISPLACEMENT_SCALE 0x9dd8612eu

float3 MaterialsProgramCameraPosition()
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    StructuredBuffer<Camera> cameras = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::CameraBuffer)];
    return cameras[perFrame.mainCameraIndex].positionWorldSpace.xyz;
}

// The parallax fade at the sample's distance from the camera (as the fixed path's parallax faded): 1 without a fade range, 0 past
// its end; 0 when parallax is off.
float MaterialsProgramParallaxFade(MaterialsHostSample s)
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    if (perFrame.parallaxOcclusionMappingEnabled == 0u)
    {
        return 0.0f;
    }
    const float3 delta = MaterialsProgramCameraPosition() - s.geo.positionWS;
    const float fadeStart = max(perFrame.heightFadeStartDistance, 0.0f);
    const float fadeEnd = max(perFrame.heightFadeEndDistance, 0.0f);
    if (!(fadeEnd > fadeStart))
    {
        return 1.0f;
    }
    const float distanceSquared = dot(delta, delta);
    if (distanceSquared >= fadeEnd * fadeEnd)
    {
        return 0.0f;
    }
    return 1.0f - smoothstep(fadeStart, fadeEnd, sqrt(max(distanceSquared, 1.0e-10f)));
}

// A named geometry stream (MATERIALS_INPUT_STREAM; Materials_Overhaul_Plan.md §11.4 Q2 (c), OP8.3): a named attribute set of the
// sample's mesh, found by name id in the mesh template's row of Builtin::MaterialPrograms::MeshStreams (BrMeshStreams.h: word 0
// the row count, word 1 + t the offset of row t's list or 0, a list [count, (id, set) ...]). False where the mesh has no such
// set: the declaration's default. Raster samples, points and voxels carry no named sets. Gives the UV set the stream reads; where
// it is true, MaterialsProgramUvSet reads it as CLod's fetch does.
bool MaterialsProgramMeshStreamSet(MaterialsHostSample s, uint id, out uint uvSet)
{
    uvSet = 0u;
#if defined(MATERIALS_HOST_RASTER_SAMPLE) || defined(MATERIALS_HOST_POINT_ONLY) || defined(PSO_CLOD_VOXEL)
    return false;
#else
    const uint tableIndex = OptionalResourceDescriptorIndex(Builtin::MaterialPrograms::MeshStreams);
    if (tableIndex == 0xFFFFFFFFu || s.pointUvSet != MATERIALS_HOST_NOT_POINT)
    {
        return false;
    }
    StructuredBuffer<uint> table = ResourceDescriptorHeap[tableIndex];
    const uint meshTemplate = ClodHostLoadDrawRecord(s.geo.drawRecordIndex).meshTemplateIndex;
    if (meshTemplate >= table[0])
    {
        return false;
    }
    const uint list = table[1u + meshTemplate];
    if (list == 0u)
    {
        return false;
    }
    const uint count = table[list];
    for (uint entry = 0u; entry < count; ++entry)
    {
        if (table[list + 1u + entry * 2u] == id)
        {
            uvSet = table[list + 2u + entry * 2u];
            return true;
        }
    }
    return false;
#endif
}

bool MaterialsHostInput(MaterialsHostSample s, uint source, uint id, uint slot, out float4 value, out float4 ddx, out float4 ddy)
{
    value = 0.0f.xxxx;
    ddx = 0.0f.xxxx;
    ddy = 0.0f.xxxx;
    // The inputs that read a UV set (a mesh stream, a tangent frame, a UV set) choose it first and fetch it at one place below. A
    // program calls this once per input, and DXC inlines the whole body at each call before the input's id folds the rest away:
    // one fetch site is one copy of CLod's UV decode per call instead of three (compile time; the code that runs is the same).
    uint uvSet = 0xFFFFFFFFu;
    uint uvUse = 0u; // 1: the set's value and gradients, 2: a tangent frame axis, 3: a mesh stream
    bool tangent = false;
    if (source == MATERIALS_INPUT_STREAM && id != MATERIALS_PROGRAM_INPUT_UV1 && id != MATERIALS_PROGRAM_INPUT_UV2 &&
        id != MATERIALS_PROGRAM_INPUT_UV3 && id != MATERIALS_PROGRAM_INPUT_UV0 && id != MATERIALS_PROGRAM_INPUT_COLOR0)
    {
        // A geometric name read as a stream (uv1, color0) is the host's own; any other name is the mesh's.
        if (!MaterialsProgramMeshStreamSet(s, id, uvSet))
        {
            return false;
        }
        uvUse = 3u;
    }
    else switch (id)
    {
    case MATERIALS_PROGRAM_INPUT_PWORLD:
        value = float4(s.geo.positionWS, 1.0f);
        ddx = float4(s.geo.dpdxWS, 0.0f);
        ddy = float4(s.geo.dpdyWS, 0.0f);
        return true;
    case MATERIALS_PROGRAM_INPUT_POBJECT:
    case MATERIALS_PROGRAM_INPUT_PMODEL:
        value = float4(s.geo.posOS, 1.0f);
        ddx = float4(s.geo.dpdxOS, 0.0f);
        ddy = float4(s.geo.dpdyOS, 0.0f);
        return true;
    case MATERIALS_PROGRAM_INPUT_NWORLD:
#if defined(MATERIALS_HOST_RASTER_SAMPLE)
        if (!s.geo.hasNormal)
        {
            return false;
        }
#endif
        value = float4(normalize(s.geo.normalWS), 0.0f);
        return true;
    case MATERIALS_PROGRAM_INPUT_NOBJECT:
    case MATERIALS_PROGRAM_INPUT_NMODEL:
#if defined(MATERIALS_HOST_RASTER_SAMPLE)
        if (!s.geo.hasNormal)
        {
            return false;
        }
#endif
        value = float4(normalize(s.geo.normalOS), 0.0f);
        return true;
    case MATERIALS_PROGRAM_INPUT_TWORLD:
    case MATERIALS_PROGRAM_INPUT_BWORLD:
    case MATERIALS_PROGRAM_INPUT_TWORLD1:
    case MATERIALS_PROGRAM_INPUT_BWORLD1:
    case MATERIALS_PROGRAM_INPUT_TWORLD2:
    case MATERIALS_PROGRAM_INPUT_BWORLD2:
    case MATERIALS_PROGRAM_INPUT_TWORLD3:
    case MATERIALS_PROGRAM_INPUT_BWORLD3:
    {
        tangent = id == MATERIALS_PROGRAM_INPUT_TWORLD || id == MATERIALS_PROGRAM_INPUT_TWORLD1 || id == MATERIALS_PROGRAM_INPUT_TWORLD2 ||
            id == MATERIALS_PROGRAM_INPUT_TWORLD3;
        uvSet = (id == MATERIALS_PROGRAM_INPUT_TWORLD1 || id == MATERIALS_PROGRAM_INPUT_BWORLD1) ? 1u
            : (id == MATERIALS_PROGRAM_INPUT_TWORLD2 || id == MATERIALS_PROGRAM_INPUT_BWORLD2) ? 2u
            : (id == MATERIALS_PROGRAM_INPUT_TWORLD3 || id == MATERIALS_PROGRAM_INPUT_BWORLD3) ? 3u : 0u;
        if (!MaterialsProgramTangentFrameOffered(s))
        {
            return false;
        }
        uvUse = 2u;
        break;
    }
    case MATERIALS_PROGRAM_INPUT_VWORLD:
    {
#if defined(MATERIALS_HOST_SHADES_RAY_HIT)
        value = float4(g_materialsHostRayDirection, 0.0f);
        return true;
#else
        const float3 v = s.geo.positionWS - MaterialsProgramCameraPosition();
        const float l = dot(v, v);
        if (!(l > 0.0f))
        {
            return false;
        }
        value = float4(v * rsqrt(l), 0.0f);
        return true;
#endif
    }
    case MATERIALS_PROGRAM_INPUT_BR_PARALLAX_SCALE:
    case MATERIALS_PROGRAM_INPUT_BR_PARALLAX_FADE:
    {
        const float fade = MaterialsProgramParallaxFade(s);
        ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
        value = (id == MATERIALS_PROGRAM_INPUT_BR_PARALLAX_SCALE ? perFrame.objectParallaxHeightScale * fade : fade).xxxx;
        return true;
    }
    case MATERIALS_PROGRAM_INPUT_BR_DISPLACEMENT_SCALE:
    case MATERIALS_PROGRAM_INPUT_TERRAIN_DISPLACEMENT_SCALE:
    {
        // The renderer's displacement scales, whose ranges the program table's bounds take (BrMaterialPrograms.cpp).
        ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
        value = max(id == MATERIALS_PROGRAM_INPUT_BR_DISPLACEMENT_SCALE ? perFrame.objectReyesDisplacementScale
            : perFrame.terrainReyesDisplacementScale, 0.0f).xxxx;
        return true;
    }
    case MATERIALS_PROGRAM_INPUT_TIME:
    case MATERIALS_PROGRAM_INPUT_FRAME:
    {
        ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
        if (g_materialsPreviousFrame)
        {
            value = (id == MATERIALS_PROGRAM_INPUT_TIME ? perFrame.previousMaterialTimeSeconds : float(perFrame.frameIndex) - 1.0f).xxxx;
            return true;
        }
        value = (id == MATERIALS_PROGRAM_INPUT_TIME ? perFrame.materialTimeSeconds : float(perFrame.frameIndex)).xxxx;
        return true;
    }
    case MATERIALS_PROGRAM_INPUT_COLOR0:
#if defined(MATERIALS_HOST_RASTER_SAMPLE) && !CLOD_RASTER_SAMPLE_WANTS(CLOD_RASTER_SAMPLE_COLOR)
        return false; // the coverage did not ask for the colour stream (BrCoverageRasterSampleRequirements)
#endif
        if (s.pointUvSet != MATERIALS_HOST_NOT_POINT)
        {
            return false;
        }
        value = s.geo.vertexColor;
        return true;
    case MATERIALS_PROGRAM_INPUT_UV0:
        uvSet = 0u;
        uvUse = 1u;
        break;
    case MATERIALS_PROGRAM_INPUT_UV1:
        uvSet = 1u;
        uvUse = 1u;
        break;
    case MATERIALS_PROGRAM_INPUT_UV2:
        uvSet = 2u;
        uvUse = 1u;
        break;
    case MATERIALS_PROGRAM_INPUT_UV3:
        uvSet = 3u;
        uvUse = 1u;
        break;
    default:
        return false;
    }
    if (uvUse == 1u && !MaterialsProgramHasUvSet(s, uvSet))
    {
        return false;
    }
    const MaterialsHostUv uv = MaterialsProgramUvSet(s, uvSet);
    if (uvUse == 2u)
    {
        float3 t, b;
        if (!MaterialsProgramCotangentFrame(s, uv, t, b))
        {
            return false;
        }
        value = float4(tangent ? t : -b, 0.0f);
        return true;
    }
    if (uvUse == 3u)
    {
        // A mesh stream reads as stored.
        value = float4(uv.uv, 0.0f, 0.0f);
        ddx = float4(uv.dUVdx, 0.0f, 0.0f);
        ddy = float4(uv.dUVdy, 0.0f, 0.0f);
        return true;
    }
    // MaterialX space (Materials_Language_Reference.md §1.2): the streams are stored top-left, so texcoord is (u, 1 - v) with
    // its v gradients negated; every sample flips back.
    value = float4(uv.uv.x, 1.0f - uv.uv.y, 0.0f, 0.0f);
    ddx = float4(uv.dUVdx.x, -uv.dUVdx.y, 0.0f, 0.0f);
    ddy = float4(uv.dUVdy.x, -uv.dUVdy.y, 0.0f, 0.0f);
    return true;
}

float4x4 MaterialsHostSpaceMatrix(MaterialsHostSample s, uint id, uint slot)
{
    if (id == MATERIALS_PROGRAM_MATRIX_OBJECT_TO_WORLD || id == MATERIALS_PROGRAM_MATRIX_MODEL_TO_WORLD)
    {
        return s.geo.obj.model;
    }
    return float4x4(1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f);
}

// The procedural texture's address modes (samplerIndex bits 0-3 u, 4-7 v: 0 periodic, 1 clamp, 2 mirror, 3 constant, clamped
// here; the program tests the outside) and texel: MaterialsCodegenGpuTests' MaterialsTestTexel and TestTexel, bit for bit.
float MaterialsProgramProceduralAddress(float x, uint mode)
{
    if (mode == 1u || mode == 3u)
    {
        return saturate(x);
    }
    if (mode == 2u)
    {
        const float t = x - 2.0f * floor(x / 2.0f);
        return t > 1.0f ? 2.0f - t : t;
    }
    return x - floor(x);
}

float4 MaterialsProgramProceduralTexel(uint file, float2 uv)
{
    const float k = frac(float(file) * 0.618034f);
    const float tau = 6.28318530718f;
    return float4(0.5f + 0.35f * sin(tau * (uv.x + k)), 0.5f + 0.35f * cos(tau * (uv.y + 0.5f * k)),
        0.5f + 0.3f * sin(tau * (uv.x + uv.y + 0.25f * k)), 0.6f + 0.3f * cos(tau * (uv.x - uv.y + k)));
}

float4 MaterialsHostSampleRole(MaterialsHostSample s, MaterialBindingSpanEntry entry, uint role, uint sampleId, float2 uv, float2 ddx, float2 ddy)
{
    if ((entry.descriptorIndex & MATERIALS_PROGRAM_PROCEDURAL_TEXTURE) != 0u && entry.descriptorIndex != 0xFFFFFFFFu)
    {
        const float2 a = float2(MaterialsProgramProceduralAddress(uv.x, entry.samplerIndex & 15u),
            MaterialsProgramProceduralAddress(uv.y, (entry.samplerIndex >> 4u) & 15u));
        return MaterialsProgramProceduralTexel(entry.descriptorIndex & ~MATERIALS_PROGRAM_PROCEDURAL_TEXTURE, a);
    }
    if (entry.descriptorIndex == 0xFFFFFFFFu || entry.samplerIndex == 0xFFFFFFFFu)
    {
        if (s.pointUvSet != MATERIALS_HOST_NOT_POINT)
        {
            g_materialsHostPointMissingTexture = true;
        }
        return 1.0f.xxxx;
    }
    Texture2D<float4> texture = ResourceDescriptorHeap[NonUniformResourceIndex(MaterialsHostResolveTextureDescriptor(entry.descriptorIndex, entry.streamingTextureID))];
    SamplerState sampler = SamplerDescriptorHeap[NonUniformResourceIndex(entry.samplerIndex)];
    // The resolved descriptor is the streamed texture's resident image, so the sample keeps to the resident mips. Streaming's
    // demand comes from the kernel's footprint per coordinate base (MATERIALS_PROGRAM_FOOTPRINTS), not from samples, except for a
    // texture handle from data (MATERIALS_ROLE_DATA, a record list's field: OP9.2, LS3): it is none of the instance's textures,
    // so the sample reports it, per texture, at the sample's gradients (where the kernel reports footprints: not at points or
    // raster samples).
#if !defined(MATERIALS_HOST_POINT_ONLY) && !defined(MATERIALS_HOST_RASTER_SAMPLE)
    if (role == MATERIALS_ROLE_DATA && entry.streamingTextureID != 0u && s.pointUvSet == MATERIALS_HOST_NOT_POINT)
    {
        const TextureStreamingGPUInfo info = LoadTextureStreamingInfo(entry.streamingTextureID);
        uint width, height, mips;
        texture.GetDimensions(0u, width, height, mips);
        const float2 scale = ResolveTextureStreamingTexelScale(info, width, height);
        RecordTextureStreamingFeedback(info, entry.streamingTextureID, ddx * scale, ddy * scale);
    }
#endif
    return texture.SampleGrad(sampler, uv, ddx, ddy);
}

#if !defined(MATERIALS_HOST_POINT_ONLY) && !defined(MATERIALS_HOST_RASTER_SAMPLE)
// A glint closure with no coordinate of its own takes UV set 0 (D3D texture space).
void MaterialsHostDefaultGlintUv(MaterialsHostKernelInput input, out float2 uv, out float2 dUVdx, out float2 dUVdy)
{
    const MaterialsHostUv set0 = MaterialsHostReadUvSet(input.geo, 0u);
    uv = set0.uv;
    dUVdx = set0.dUVdx;
    dUVdy = set0.dUVdy;
}
#endif

bool MaterialsHostFieldSurface(MaterialsHostSample s, uint id, uint slot, out MaterialsClosure closure)
{
    closure = MaterialsDefaultClosure();
    return false;
}

#endif // HOST_MATERIALS_PROGRAM_HOST_HLSLI
