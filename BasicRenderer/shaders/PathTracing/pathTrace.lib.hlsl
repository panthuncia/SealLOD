// Reference path tracer. One state object: PathTracePass.h lists its shaders and hit groups.
//
// Hit group index = ray contribution (0 radiance, 1 shadow) + instance contribution (the host's, 0 for every instance:
// clodHostRasterMaterial.hlsli ClodHostRayHitGroupContribution), with a multiplier of 1 because records are laid out in that
// order.
//
// Recursion depth is 1. A closest hit evaluates the material, samples the BSDF and one light, and returns the next ray and an
// unoccluded light contribution. Ray generation traces that shadow ray itself, inline, so shading never holds traversal state.
//
// Alpha tests use one fixed mip per texture, which opacity micromaps are baked against: see clodRayTracingAlpha.hlsli.
#define CLOD_RT_FIXED_ALPHA_MIP 1
// Every hit through its normal form (pathTracingBsdf.hlsli; PathTracePass declares Materials::Slab::*). Hits have no surface
// targets: the form is lit and sampled in registers. This library's own closest hit is the unbound one, which ends the path
// (stage 14c); every material, terrain included (OP7.3), shades in its program's hit group.
//
// Material programs (OP5 stage 9; docs/material/Materials_Cutover.md): each program has a hit group of its own, whose closest
// hit is this file compiled with PATH_TRACE_PROGRAM, the program's defines (MATERIAL_PROGRAM_FILE, MATERIAL_PROGRAM) and
// PATH_TRACE_PROGRAM_EXPORT, its export name. It holds only that closest hit, which evaluates the program's fitted kernel at the
// hit (pathTracingProgram.hlsli) and shades the form as the fixed closest hit does (PathTraceShadeForm). After the radiance
// trace, ray generation finds the hit's material row and selects its program's hit group (PathTraceProgramGroup,
// HitObject::SetShaderTableIndex) before reordering and invoking. Every library of the state object reads the same descriptor
// slots: the program libraries are compiled with this library's slot list (PSOManager, RayTracingPipelineRecipe::libraries),
// and PathTraceProgramSlots keeps every name their host reads in it.
#define LIGHTING_SLAB_SURFACES 1
#define SLAB_LIGHTING_NO_STORAGE 1
// What crosses a thin sheet alone without scattering goes straight on (PathTracePassStraight, and the shadow rays): its lobe leaves it out.
#define SLAB_SURFACE_STRAIGHT_THROUGH_APART 1
#if !defined(PATH_TRACE_PROGRAM)
#define MATERIALS_FORM_MAX_CLOSURES 3
#endif
// The CLod fetch as DXR hit shaders use it: no wave ops, no screen derivatives (a ray cone's instead), and streaming requests
// from primary hits only (materialTextureStreaming.hlsli, the terrain module's TERRAIN_SECONDARY_HITS). These defines shape
// what utilities.hlsli and the fetch compile, so they come before every include.
#if defined(PSO_CLOD_SKINNING) || defined(PSO_CLOD_VOXEL) || defined(PSO_CLOD_REYES_PATCH)
#error Path hits only trace static triangles
#endif
#define CLOD_RESOLVE_PATH_HIT 1
// The library and its providers name more than 64 resources (cbuffers.hlsli).
#define ORG_DESCRIPTOR_SLOTS_96 1
#define CLOD_RESOLVE_RAY_HIT 1
// Unused transmission costs nothing (D136, pre-OP11). Ray generation compiles the interiors, the random walk and the path's
// wavelength only when some program of the scene can transmit (PATH_TRACE_SCENE_TRANSMITS, PathTraceSceneTransmits). A program's
// closest hit compiles the transmission lobe, the interior events, the walk's exit and dispersion only when its surface can
// transmit and the scene does (PATH_TRACE_PROGRAM_TRANSMITS, from SlabCore's GeneratedProgram::transmits; a hit is compiled
// against the main library's slot list, not its defines: PathTracePrograms.cpp). The payload keeps one layout
// (PATH_TRACE_PAYLOAD_INTERIOR) in every library: a lean one measured within noise of it, and a hit whose payload outgrows its
// caller's hung the device (pre-OP11 probes; Materials_Cutover.md D136). Ray generation zeroes the payload before each trace,
// which is a lean hit's "no interior event".
#if defined(PATH_TRACE_PROGRAM)
#if defined(PATH_TRACE_PROGRAM_TRANSMITS) && !PATH_TRACE_PROGRAM_TRANSMITS
#define SLAB_SURFACE_TRANSMISSION 0
#endif
#elif defined(PATH_TRACE_SCENE_TRANSMITS) && !PATH_TRACE_SCENE_TRANSMITS
#define SLAB_SURFACE_TRANSMISSION 0
#endif
#define PATH_TRACE_PAYLOAD_INTERIOR 1
// Diagnostic cost breakdowns, set only through a live PSO recompile: 2 no shadow rays, 3 no alpha tests, 4 primary rays only,
// 5 no alpha tests on hierarchy roots' instances. 0 is the real path tracer.
#ifndef PATH_TRACE_EXPERIMENT
#define PATH_TRACE_EXPERIMENT 0
#endif

// The hit's cluster and its assembly transform (a part instance's, from its TLAS row; the sentinel for the draw's own
// clusters), which CLod's path hit fetch sets and reads (clodFetchPathHit.hlsli).
static uint4 g_clodRtPackedCluster;
static uint g_clodRtHitTransformIndex = 0xFFFFFFFFu;

#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "include/visUtilCommon.hlsli"
#include "PerPassRootConstants/visUtilRootConstants.h"
#include "CLodShaders/include/clodScene.hlsli"
#include "include/skinningCommon.hlsli"
#include "Common/defines.h"
#include "include/loadingUtils.hlsli"
#include "include/vertex.hlsli"
#include "include/utilities.hlsli"
#include "include/waveIntrinsicsHelpers.hlsli"
#include "include/visibilityPacking.hlsli"
#include "include/clodStructs.hlsli"
#include "include/clodPageAccess.hlsli"
#include "include/sggxCommon.hlsli"
#include "include/visibleClusterPacking.hlsli"
#include "include/vertexLayout.hlsli"
#include "CLodShaders/include/clodFetch.hlsli"
#include "CLodHost/clod_material.hlsli"
#include "CLodShaders/CLod/RootConstants/clodRayTracingSetupRootConstants.h"
#include "include/clodRayTracingScene.hlsli"
// The pass's descriptor index for the CLAS info buffer: the root constant the compute RT passes use.
#ifndef CLOD_PATH_HIT_CLAS_INFO_SRV
#define CLOD_PATH_HIT_CLAS_INFO_SRV CLOD_RT_SEC_CLAS_INFO_SRV
#endif
#include "CLodShaders/include/clodFetchPathHit.hlsli"
#if !defined(PATH_TRACE_PROGRAM)
// The closure tables' loads ahead of the ray hit test: with the coverage dispatch (MATERIALS_COVERAGE_DISPATCH, OP6.3c2) the
// any-hit shaders and the inline shadow rays evaluate class 3 programs' coverage (clodHostRayMaterial.hlsli), whose program
// code includes the slab tables; they must see the real loads, which the BSDF reads later too, not the hit test's stubs.
#include "MaterialsShaders/include/slabTableLoads.hlsli"
#endif
#include "include/clodRayTracingHits.hlsli"
#if defined(PATH_TRACE_PROGRAM)
#include "include/pathTracingProgram.hlsli"
#include "include/materials/materialRowRecord.hlsli"
#endif
#if !defined(PATH_TRACE_PROGRAM)
// For the slot scan only (PathTraceProgramSlots): CLod's normal spread, which the terrain's surface node applies at a hit, and the
// provider resource sets the passes declare (MATERIALS_PROVIDER_RESOURCE_SLOTS, BasicRenderer's BrProviderResources.h: a
// generated file naming each set's resources, MaterialsProviderResourceSlotScan).
#include "include/materials/clodNormalSpreadApply.hlsli"
#if defined(MATERIALS_PROVIDER_RESOURCE_SLOTS)
#include MATERIALS_PROVIDER_RESOURCE_SLOTS
#endif
#endif
#include "include/pathTracingBsdf.hlsli"
#include "include/pathTracingLights.hlsli"
#include "include/pathTracingWatch.hlsli"
#include "include/lens/lensCamera.hlsli"

// Cost breakdown only (PATH_TRACE_EXPERIMENT): 3 skips every alpha test, 5 those of hierarchy roots'
// instances (merged geometry, whose templates have a material palette), treating the candidate as opaque.
bool PathTraceSkipAlphaTest(uint instanceID)
{
    if (PATH_TRACE_EXPERIMENT == 3) return true;
    if (PATH_TRACE_EXPERIMENT == 5) return CLodTemplateHasPalette(LoadMeshTemplateForDrawRecord(LoadInstanceDrawRecord(CLodRtInstanceDraw(instanceID))));
    return false;
}

// Payload access qualifiers aren't used, and the library compiles with -disable-payload-qualifiers: the engine's shader
// preprocessor can't parse them, and without a clean parse it can't prune descriptor names, whose number is limited (cbuffers.hlsli).
struct PathTracePayload
{
    float3 emitted; // Surface emission, or sky on a miss. Before throughput.
    uint rngState;
    float3 weight; // BSDF sample weight over its PDF, for what comes after this hit.
    uint rngIncrement;
    float3 nextOrigin;
    float hitT; // Negative when the path ends here.
    uint nextDirection;
    uint shadowDirection;
    float shadowTMax; // Zero when there is no shadow ray to trace.
    float3 unoccluded; // Light contribution if the shadow ray misses. Before throughput.
    float coneWidth;
    float coneSpread; // Grows with each rough bounce, for the footprint of material samples.
    float alphaConeSpread; // Unused while alpha tests take a fixed mip (CLOD_RT_FIXED_ALPHA_MIP), kept for the cone-mip test.
    uint bounce;
    float bsdfPdf; // In: the density the ray was sampled with (0 for a camera ray), for a miss's MIS weights. Out: the next ray's.
#if PATH_TRACE_PAYLOAD_INTERIOR
    // Every library of the state object has the same layout, whether it compiles transmission or not (D136).
    float3 throughOrigin; // Out: the spawn point across the surface, for a next or shadow ray that crosses it.
    uint interiorEvent;   // In: PATH_TRACE_INTERIOR_WALK on a random walk's segment. Out: PATH_TRACE_INTERIOR_* bits.
    uint4 medium;         // Out, with PATH_TRACE_INTERIOR_SUBSURFACE: the SUBSURFACE extension's words (sigma_a, sigma_s, g; OP10.6).
                          // A walk's exit: x is asuint of the hit's distance. With PATH_TRACE_INTERIOR_ABSORB: the INTERIOR's words,
                          // x its strength and w its IOR as floats (PathTraceFindVolume).
                          // In, but on a walk's segment: x and y the IORs, as floats, of the medium the ray is in and of the one around it.
    float wavelength;     // In/out (OP10.9): the path's wavelength (nm) once a dispersive surface has chosen one; 0 before.
#endif
};

// A hit's interior events (OP10.4). The next ray crosses the surface into the object (ENTER) or out of it (EXIT), or the
// shadow ray starts across it (SHADOW_THROUGH). Ray generation keeps the interior depth: a ray inside sees back faces (no
// culling), and the depth is capped at PATH_TRACE_INTERIOR_MAX_DEPTH. The media (absorption on the way, OP10.9) and the
// random walk (OP10.6) join later; the depth is the stack until then.
#define PATH_TRACE_INTERIOR_ENTER 0x1u
#define PATH_TRACE_INTERIOR_EXIT 0x2u
#define PATH_TRACE_INTERIOR_SHADOW_THROUGH 0x4u
// OP10.5: the next ray crosses a thin-walled surface (a Slab closure's diffuse transmission): it starts across the surface. On a
// double-sided surface the depth stays, as nothing was entered. A single-sided surface's mesh is closed (why its back faces are
// culled), so crossing its wall also enters it (front face) or leaves it (back face): the rays inside a closed thin-walled object
// see its back faces (D144: they left through the far wall, culled, while the light samples' shadow rays stopped at it).
#define PATH_TRACE_INTERIOR_THIN 0x8u
// OP10.6: the next ray enters a volumetric subsurface (a Slab closure's SUBSURFACE extension, its medium in payload.medium): ray
// generation runs the random walk inside, then the hit that ends a segment is the walk's exit (PATH_TRACE_INTERIOR_WALK, in).
#define PATH_TRACE_INTERIOR_SUBSURFACE 0x10u
#define PATH_TRACE_INTERIOR_WALK 0x20u
// OP10.7: with WALK, the segment is the hybrid estimator's probe ray, cast from outside the object back onto it: its hit is the
// exit of the multiple-scattering profile's sample (outward toward the ray's origin); payload.medium.y returns the exit's geometric
// normal (packed).
#define PATH_TRACE_INTERIOR_PROBE 0x40u
// OP10.9: with ENTER or EXIT, the volume entered or left absorbs (Beer-Lambert): payload.medium holds its INTERIOR words, whose
// sigma_a ray generation applies over every segment inside. Ray generation keeps the medium the path is in and the one around it,
// and hands their IORs to each hit, whose thick interface is relative to the medium on its other side.
#define PATH_TRACE_INTERIOR_ABSORB 0x80u
// The next ray takes no bounce: it goes on through a surface with specular transmission, or on inside a thick one's object (an
// internal reflection). pathTracingMaxBounces counts what light scatters off, so a path that ends at an object's far interface
// would show every clear object black. Past PATH_TRACE_FREE_CROSSINGS_SURE the path goes on by Russian roulette, which keeps
// stacked glass right on average, and past PATH_TRACE_MAX_FREE_CROSSINGS a crossing takes a bounce. Ray generation hands the count
// so far to each hit in interiorEvent's high half, whose bounce number stays the hit's index along the path.
#define PATH_TRACE_INTERIOR_FREE 0x100u
#define PATH_TRACE_INTERIOR_CROSSINGS_SHIFT 16u
#define PATH_TRACE_FREE_CROSSINGS_SURE 16u
#define PATH_TRACE_MAX_FREE_CROSSINGS 64u
#define PATH_TRACE_INTERIOR_MAX_DEPTH 4u

// Whether the path goes on after a hit whose sampled ray takes a bounce: the light sample shares with the BSDF ray only then.
bool PathTraceBouncesLeft(uint hitIndex, uint freeCrossings)
{
    return hitIndex - freeCrossings + 1u < CLOD_RT_PT_MAX_BOUNCES;
}

#if SLAB_SURFACE_TRANSMISSION
// Whether every closure that transmits is thin-walled: a Slab closure transmits only through its folded diffuse transmission,
// which is thin (DIFFUSE_TRANSMISSION), and a thin sheet (THIN_MEDIUM) by its own lobe; another registered kind's transmission
// enters its object (OP10.4). A surface mixing the two crosses as the thick one does.
bool PathTraceThinTransmission(MaterialsLightingSurface s)
{
    [unroll]
    for (uint c = 0u; c < MATERIALS_LIGHTING_MAX_CLOSURES; ++c) {
        bool thinKind = s.closures[c].kind == SLAB_CLOSURE_KIND_SLAB;
#if SLAB_REGISTERED_THIN_SHEET_CLOSURE_KINDS != 0
        thinKind = thinKind || MaterialsKindIsThinSheet(s.closures[c].kind);
#endif
        if ((s.transmitting & (1u << c)) != 0u && !thinKind) {
            return false;
        }
        // OP10.9: a Slab closure's specular transmission with a volume is thick.
        if ((s.transmitting & (1u << c)) != 0u && s.closures[c].p2.w < 0.0f && !SlabUnpackSpecularTransmission(s.closures[c].p2.w).thin) {
            return false;
        }
    }
    return true;
}

// Whether a Slab closure of the surface transmits specularly (PATH_TRACE_INTERIOR_FREE).
bool PathTraceSpecularTransmission(MaterialsLightingSurface s)
{
    bool found = false;
    [unroll]
    for (uint c = 0u; c < MATERIALS_LIGHTING_MAX_CLOSURES; ++c) {
        found = found || ((s.transmitting & (1u << c)) != 0u && s.closures[c].kind == SLAB_CLOSURE_KIND_SLAB && s.closures[c].p2.w < 0.0f);
    }
    return found;
}
#endif

// ---- The subsurface random walk (OP10.6; Materials_Overhaul_Plan.md §11.7, "Subsurface: the design") ----------------------
// The path tracer's reference for volumetric subsurface: a Slab closure with a SUBSURFACE extension of weight w is lit, by default,
// as the random walk inside its mesh. Its diffuse albedo holds the local fallback mix(base, A, w) (the lowering's), so the walk takes
// w A out of it and gives the closure a diffuse transmission lobe of albedo w (OP10.5's lobe: entry weight w (1 - E(mu_v)), the
// direction inward by (1 - E(mu)) mu). Inside, ray generation walks the homogeneous medium (sigma_a, sigma_s from OpenPBR's
// conversion, Henyey-Greenstein g), sampling each free flight in one channel picked by a CDF over the path's throughput, with the
// one-sample spectral MIS weight; the walk's scatterings take no bounce. The surface hit that ends a segment is the exit: diffuse
// transmission out of the medium, (1 - E(mu_l)) / (1 - E_avg) cos / pi (its albedo over the hemisphere is 1), with a light
// sample there. For a thick object the walk's energy is w (1 - E(mu_v)) R, R the medium's diffuse reflectance, which is A by the
// conversion: the fallback's own (SlabSubsurfaceTests measure R against A). PATH_TRACE_FLAG_SUBSURFACE_FALLBACK (the host's
// BR_PT_SUBSURFACE_FALLBACK=1) shades the fallback instead. Light behind an entry point does not cross it (it walks).
#define PATH_TRACE_FLAG_SUBSURFACE_FALLBACK (1u << 16) // BasicRenderer's own bit of CLOD_RT_PT_FLAGS (PathTracePass.h)
// OP10.7: the hybrid estimator (Zhang and d'Eon 2025; slabSubsurfaceHybrid.hlsli) is the default. At the entry, one branch per path:
// with probability P (the multiple-scattering profile's share of the energy, in [0.1, 0.9]) a radius from the profile, projected
// onto the object by a probe ray along one of three axes (n, t, b), its hit x the exit, weight R(|x - p|) over the density of all
// three projections (SlabSubsurfaceProbeDensity) and P; otherwise the walk traces orders 0 and 1 (it ends at its second scattering),
// weight 1 / (1 - P). The flag (the host's BR_PT_SUBSURFACE_WALK=1) runs the full walk instead: the reference.
#define PATH_TRACE_FLAG_SUBSURFACE_WALK (1u << 17)
#define PATH_TRACE_WALK_MAX_SCATTERS 256u
#if SLAB_SURFACE_TRANSMISSION
#include "MaterialsShaders/include/slabExtensionInterior.hlsli"
// The SUBSURFACE (INTERIOR) words' medium: what ray generation's walk reads from payload.medium.
void PathTraceDecodeMedium(uint4 words, out float3 sigmaA, out float3 sigmaS, out float g)
{
    sigmaA = float3(SlabInteriorDecodeCoefficient(words.y), SlabInteriorDecodeCoefficient(words.y >> 16), SlabInteriorDecodeCoefficient(words.z));
    sigmaS = float3(SlabInteriorDecodeCoefficient(words.z >> 16), SlabInteriorDecodeCoefficient(words.w), SlabInteriorDecodeCoefficient(words.w >> 16));
    g = (float((words.x >> 1) & 0xffffu) - 32767.0f) / 32767.0f;
}

#endif
#if SLAB_SURFACE_TRANSMISSION && defined(SLAB_EXTENSION_KIND_INTERIOR) && MATERIALS_REGISTERED_EXTENSIONS
// OP10.9: the INTERIOR words of the first Slab closure with thick specular transmission (its volume, for Beer-Lambert, and in w,
// which only scattering uses, its IOR), or false.
bool PathTraceFindVolume(MaterialsLightingSurface s, out uint4 words)
{
    words = 0u.xxxx;
    bool found = false;
    [unroll]
    for (uint c = 0u; c < MATERIALS_LIGHTING_MAX_CLOSURES; ++c) {
        const uint list = s.extensionList[c];
        const bool thick = s.closures[c].weight > 0.0f && s.closures[c].kind == SLAB_CLOSURE_KIND_SLAB && s.closures[c].p2.w < 0.0f
            && !SlabUnpackSpecularTransmission(s.closures[c].p2.w).thin;
        [unroll]
        for (uint k = 0u; k < MATERIALS_EXTENSION_SLOTS; ++k) {
            if (!found && thick && k < MaterialsExtensionListCount(list) && MaterialsExtensionListKind(list, k) == SLAB_EXTENSION_KIND_INTERIOR) {
                words = s.extensionWords[c][k * MATERIALS_EXTENSION_SLOT_UNITS];
                // The slot's strength thins the medium (SlabCore ScaledInterior): sigma_a times it, applied by ray generation.
                words.x = asuint(saturate(s.extensionStrength[c][k]));
                words.w = asuint(SlabClosureSlabIor(s.closures[c], SlabUnpackSpecularTransmission(s.closures[c].p2.w)));
                found = true;
            }
        }
    }
    return found;
}

// OP10.9: the largest dispersion among the surface's Slab closures with specular transmission (0 for none).
float PathTraceDispersion(MaterialsLightingSurface s)
{
    float d = 0.0f;
    [unroll]
    for (uint c = 0u; c < MATERIALS_LIGHTING_MAX_CLOSURES; ++c) {
        if (s.closures[c].weight > 0.0f && s.closures[c].kind == SLAB_CLOSURE_KIND_SLAB && s.closures[c].p2.w < 0.0f) {
            d = max(d, SlabUnpackSpecularTransmission(s.closures[c].p2.w).dispersion);
        }
    }
    return d;
}
#endif
#if SLAB_SURFACE_TRANSMISSION && defined(SLAB_EXTENSION_KIND_SUBSURFACE) && MATERIALS_REGISTERED_EXTENSIONS
#define PATH_TRACE_SUBSURFACE 1
#include "MaterialsShaders/include/slabExtensionSubsurface.hlsli"
#include "MaterialsShaders/include/slabSubsurfaceHybrid.hlsli"

// The surface's first Slab closure with a SUBSURFACE extension: its index, the extension's words and its weight (times the slot's
// strength). False for none.
bool PathTraceFindSubsurface(MaterialsLightingSurface s, out uint closure, out uint4 words, out float weight)
{
    closure = 0u;
    words = 0u.xxxx;
    weight = 0.0f;
    [unroll]
    for (uint c = 0u; c < MATERIALS_LIGHTING_MAX_CLOSURES; ++c) {
        const uint list = s.extensionList[c];
        [unroll]
        for (uint k = 0u; k < MATERIALS_EXTENSION_SLOTS; ++k) {
            if (weight == 0.0f && s.closures[c].weight > 0.0f && s.closures[c].kind == SLAB_CLOSURE_KIND_SLAB && k < MaterialsExtensionListCount(list)
                && MaterialsExtensionListKind(list, k) == SLAB_EXTENSION_KIND_SUBSURFACE) {
                closure = c;
                words = s.extensionWords[c][k * MATERIALS_EXTENSION_SLOT_UNITS];
                weight = float((words.x >> 17) & 0x1ffu) * (1.0f / 511.0f) * saturate(s.extensionStrength[c][k]);
            }
        }
    }
    return weight > 0.0f;
}

// The walk's entry: closure c's diffuse loses w A (A from the medium, the conversion's inverse) and gains a transmission lobe of
// albedo w, which its covers attenuate as they do the diffuse light it replaces (MaterialsLightingSubsurfaceThrough: the exit then
// applies no cover); the sampler is prepared again. Only for a hit from outside.
void PathTraceSubsurfaceFold(inout PathBsdfContext context, uint c, uint4 words, float weight)
{
    float3 sigmaA, sigmaS;
    float g;
    PathTraceDecodeMedium(words, sigmaA, sigmaS, g);
    const float3 sigmaT = sigmaA + sigmaS;
    const float3 A = SlabSubsurfaceMultipleScatteringAlbedo(sigmaS / max(sigmaT, 1.0e-20f), g);
    const float3 through = MaterialsLightingSubsurfaceThrough(context.lit, c);
    [unroll]
    for (uint i = 0u; i < MATERIALS_LIGHTING_MAX_CLOSURES; ++i) {
        if (i == c) {
            context.lit.closures[i].p0.rgb = max(context.lit.closures[i].p0.rgb - weight * A, 0.0f.xxx);
            context.lit.closures[i].p2.w = SlabPackTransmission(weight.xxx);
            context.lit.transmitting |= 1u << i;
            context.lit.viewThrough[i] = through;
        }
    }
    context.lobes = MaterialsSamplingPrepare(context.lit, context.viewDir);
    context.lobeProbabilities = float4(MaterialsSamplingAny(context.lobes) ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f);
}

// (1 - E(mu)) / (1 - E_avg) of a Slab closure's specular (as SlabClosureSlabEvaluateTransmission scales the lobe): the exit's factor.
float3 PathTraceSubsurfaceExitFactor(SlabSurfaceClosure c, float mu)
{
    const SlabClosure closure = SlabClosureSlabParameters(c);
    const float roughness = SlabClosureSlabRoughness(c);
    const SlabGgxAlbedo average = SlabLookupGgxAverage(roughness);
    const float3 complement = 1.0f - SlabSpecularAlbedo(closure, SlabLookupGgx(roughness, saturate(mu)), average);
    return complement / max(1.0f - SlabSpecularAverageOf(closure.f0, closure.f90, average), 1.0e-6f);
}
#else
#define PATH_TRACE_SUBSURFACE 0
#endif

// Whether two absorbing media are one: the same absorption and, within what a closure's packing loses, the same IOR.
bool PathTraceSameMedium(float3 sigmaA, float iorA, float3 sigmaB, float iorB)
{
    return all(sigmaA == sigmaB) && abs(iorA - iorB) < 1e-3f;
}

// A free flight in the walk's medium: one channel picked by the CDF over the path's throughput (channelP, kept for the MIS
// weight), its exponential distance.
float PathTraceWalkDistance(float3 sigmaT, float3 throughput, inout PathRng rng, out float3 channelP)
{
    const float3 positive = max(throughput, 0.0f.xxx);
    const float sum = positive.x + positive.y + positive.z;
    channelP = sum > 0.0f ? positive / sum : (1.0f / 3.0f).xxx;
    const float u = PathRngNext1(rng);
    const float sigma = u < channelP.x ? sigmaT.x : (u < channelP.x + channelP.y ? sigmaT.y : sigmaT.z);
    return -log(max(1.0f - PathRngNext1(rng), 1.0e-30f)) / max(sigma, 1.0e-20f);
}

// An orthonormal basis around n (Duff et al. 2017).
void PathTraceBasis(float3 n, out float3 t, out float3 b)
{
    const float sign = n.z >= 0.0f ? 1.0f : -1.0f;
    const float a = -1.0f / (sign + n.z);
    const float c = n.x * n.y * a;
    t = float3(1.0f + sign * n.x * n.x * a, sign * c, -sign * n.x);
    b = float3(c, sign + n.y * n.y * a, -n.y);
}

float3 PathTraceCosineAround(float3 n, float2 u)
{
    float3 t, b;
    PathTraceBasis(n, t, b);
    const float r = sqrt(u.x);
    const float phi = 6.28318530718f * u.y;
    return normalize(t * (r * cos(phi)) + b * (r * sin(phi)) + n * sqrt(max(1.0f - u.x, 0.0f)));
}

// Henyey-Greenstein around the propagation direction w (g > 0 forward).
float3 PathTraceSampleHg(float3 w, float g, float2 u)
{
    float cosTheta;
    if (abs(g) < 1.0e-3f) {
        cosTheta = 1.0f - 2.0f * u.x;
    }
    else {
        const float q = (1.0f - g * g) / (1.0f - g + 2.0f * g * u.x);
        cosTheta = clamp((1.0f + g * g - q * q) / (2.0f * g), -1.0f, 1.0f);
    }
    const float sinTheta = sqrt(max(1.0f - cosTheta * cosTheta, 0.0f));
    const float phi = 6.28318530718f * u.y;
    float3 t, b;
    PathTraceBasis(w, t, b);
    return normalize(t * (sinTheta * cos(phi)) + b * (sinTheta * sin(phi)) + w * cosTheta);
}

struct PathTraceShadowPayload
{
    float occluded;
    float alphaConeSpread;
};

// 16:16 octahedral. Directions take a third of the payload otherwise, and payload size costs registers on every trace.
uint PathTracePackDirection(float3 direction)
{
    direction /= abs(direction.x) + abs(direction.y) + abs(direction.z);
    float2 octahedral = direction.z >= 0.0f ? direction.xy : (1.0f - abs(direction.yx)) * select(direction.xy >= 0.0f, 1.0f.xx, -1.0f.xx);
    const uint2 encoded = uint2(saturate(octahedral * 0.5f + 0.5f) * 65535.0f + 0.5f);
    return encoded.x | (encoded.y << 16u);
}

float3 PathTraceUnpackDirection(uint packed)
{
    const float2 octahedral = float2(packed & 0xFFFFu, packed >> 16u) / 65535.0f * 2.0f - 1.0f;
    float3 direction = float3(octahedral, 1.0f - abs(octahedral.x) - abs(octahedral.y));
    const float fold = saturate(-direction.z);
    direction.xy += select(direction.xy >= 0.0f, -fold.xx, fold.xx);
    return normalize(direction);
}

float PathTraceLuminance(float3 color)
{
    return dot(color, float3(0.2126f, 0.7152f, 0.0722f));
}

// Camera rays through the lens drawn per pixel and frame, of which one is traced (PathTraceLensCameraRay): for Ray
// Reconstruction, and when accumulating. Each candidate costs a full lens transport and its share of the scene's rays
// (about 2.8 ms at 2560x1600 through the double Gauss): see SARP's docs/lens_simulation.md.
#ifndef PATH_TRACE_LENS_CANDIDATES
#define PATH_TRACE_LENS_CANDIDATES 1
#endif
#ifndef PATH_TRACE_LENS_ACCUMULATE_CANDIDATES
#define PATH_TRACE_LENS_ACCUMULATE_CANDIDATES 1
#endif

// A primary ray through the physical lens, resampled from candidateCount candidates by their weights' luminance (resampled
// importance sampling with the camera weight as the target). The traced ray's weight is
// w_s * (sum of luminances / N) / luminance(w_s): an unbiased estimate of the pixel's lens response for any N, whose spread
// is that of the N-sample average rather than of one sample. The exact pupil sampler (lensCamera.hlsli) leaves about 2-4%
// of candidates blocked, so one is enough for Ray Reconstruction: its halo around bright edges, which came from blocked
// candidates flickering, is +1% on the test chart (+8% with 14% blocked). False only when every candidate is blocked.
bool PathTraceLensCameraRay(Camera camera, float2 pixelPosition, float2 resolution, uint candidateCount, inout PathRng rng, out RayDesc ray,
    out float3 weight)
{
    ray = (RayDesc)0;
    weight = 0.0f.xxx;
    float total = 0.0f;
    float selectedTarget = 0.0f;
    [loop]
    for (uint candidate = 0u; candidate < candidateCount; ++candidate) {
        const float2 pupilSample = PathRngNext2(rng);
        const float wavelengthSample = PathRngNext1(rng);
        const float selection = PathRngNext1(rng);
        RayDesc candidateRay;
        float3 candidateWeight;
        if (!LensCameraRay(camera, pixelPosition, resolution, pupilSample, wavelengthSample, candidateRay, candidateWeight)) continue;
        // Luminance is Y, which no wavelength's response makes negative.
        const float target = PathTraceLuminance(candidateWeight);
        if (!(target > 0.0f)) continue;
        total += target;
        if (selection * total < target) {
            ray = candidateRay;
            weight = candidateWeight;
            selectedTarget = target;
        }
    }
    if (!(selectedTarget > 0.0f)) return false;
    weight *= total / (float(candidateCount) * selectedTarget);
    return true;
}

// The physical lens's motion: both view-space directions through its chief-ray mapping, as pinhole motion projects both
// positions through the unjittered matrices, each at its own frame's focus (focus breathing changes the mapping a little). A
// defocused point gets its in-focus position's motion.
float2 PathTraceLensMotion(Camera camera, float3 currentView, float3 previousView)
{
    StructuredBuffer<float4> data = LensData();
    const LensHeader header = LensLoadHeader(data);
    if (!header.valid) return 0.0f.xx;
    const LensFrame frame = LensLoadFrame(data, header, false, camera.unjitteredProjection);
    const LensFrame previousFrame = LensLoadFrame(data, header, true, camera.prevUnjitteredProjection);
    const float2 current = LensProjectViewDirection(data, header, frame.focus, frame.sensor, currentView);
    const float2 previous = LensProjectViewDirection(data, header, previousFrame.focus, previousFrame.sensor, previousView);
    return current - previous;
}

void PathTraceWritePrimaryMiss(uint2 pixel, float3 direction, Camera camera)
{
    const float3 currentView = normalize(mul(float4(direction, 0.0f), camera.view).xyz);
    const float3 previousView = normalize(mul(float4(direction, 0.0f), camera.prevView).xyz);
    RWTexture2D<float2> motion = ResourceDescriptorHeap[CLOD_RT_PT_MOTION_UAV];
    if ((CLOD_RT_PT_FLAGS & CLOD_RT_PT_FLAG_LENS) != 0u) {
        motion[pixel] = PathTraceLensMotion(camera, currentView, previousView);
    }
    else {
        const float4 currentClip = mul(float4(currentView, 1.0f), camera.unjitteredProjection);
        const float4 previousClip = mul(float4(previousView, 1.0f), camera.prevUnjitteredProjection);
        motion[pixel] = currentClip.xy / max(abs(currentClip.w), 1e-6f) - previousClip.xy / max(abs(previousClip.w), 1e-6f);
    }
    RWTexture2D<float> projectedDepth = ResourceDescriptorHeap[CLOD_RT_PT_PROJECTED_DEPTH_UAV];
    projectedDepth[pixel] = 0.0f;
    // Every guide a surface hit writes, so none keeps a surface from an earlier frame. Specular albedo is cleared by no pass:
    // left alone, sky pixels kept the albedo of whatever geometry last covered them, and Ray Reconstruction drew those stale
    // edges into the sky after the camera moved. Base colour and normal are cleared with the visibility buffer, but only
    // while that pass is in the graph.
    RWTexture2D<float4> baseColor = ResourceDescriptorHeap[CLOD_RT_PT_BASE_COLOR_UAV];
    baseColor[pixel] = 0.0f.xxxx;
    RWTexture2D<float4> normalRoughness = ResourceDescriptorHeap[CLOD_RT_PT_NORMAL_ROUGHNESS_UAV];
    normalRoughness[pixel] = 0.0f.xxxx;
    if (CLOD_RT_PT_SPECULAR_ALBEDO_UAV != CLOD_RT_PT_NO_DESCRIPTOR) {
        RWTexture2D<float4> specularAlbedo = ResourceDescriptorHeap[CLOD_RT_PT_SPECULAR_ALBEDO_UAV];
        specularAlbedo[pixel] = 0.0f.xxxx;
    }
}

// PathTracePayload::hitT of a hit whose material does not resolve: the path ends, and the hit wrote no guides.
#define PATH_TRACE_HIT_UNRESOLVED -2.0f

#if !defined(PATH_TRACE_PROGRAM)
// Material programs (OP5 stage 9): the radiance hit group a general hit's material shades in, or 0 to keep the general group,
// whose closest hit ends the path (PathTraceUnboundClosestHit, stage 14c).
// The material row is found as the closest hit finds it (the cluster's descriptor word 15 through the drawing root's palette).
// A row bound to a program (its row record's binding, then the instance's program in Materials::Programs::Rows) takes
// its program's group in the bound state object (PATH_TRACE_PROGRAM_GROUPS: word 0 the proxy's group, word 1 + p program p's,
// 0 for none). A row whose program has no group there yet takes the proxy's, when the row has a proxy instance
// (its row record's proxyRow).
#define PATH_TRACE_PROGRAM_GROUPS UintRootConstant21 // PathTracePass.h: kPathTraceProgramGroupsSlot
// closedGates: the gates the hit material's instance closes (the row record's; D193 (b)), for the reorder hint.
uint PathTraceProgramGroup(uint instanceID, uint instanceIndex, uint clasSlot, out uint closedGates)
{
    closedGates = 0u;
    if (PATH_TRACE_PROGRAM_GROUPS == CLOD_RT_PT_NO_DESCRIPTOR)
    {
        return 0u;
    }
    StructuredBuffer<uint> groups = ResourceDescriptorHeap[PATH_TRACE_PROGRAM_GROUPS];
    uint groupWords = 0u;
    uint groupStride = 0u;
    groups.GetDimensions(groupWords, groupStride);

    const uint drawRecord = CLodRtInstanceDraw(instanceID);
    const uint transformIndex = CLodRtInstanceTransform(instanceID, instanceIndex);
    StructuredBuffer<CLodRtClasInfo> clasInfo = ResourceDescriptorHeap[CLOD_RT_SEC_CLAS_INFO_SRV];
    const uint4 packed = CLodRtPackHitCluster(0u, drawRecord, clasInfo[clasSlot]);
    const uint slab = CLodVisibleClusterPageSlabDescriptorIndex(packed);
    const uint pageOffset = CLodVisibleClusterPageSlabByteOffset(packed);
    const uint descriptorWord = CLodLoadMeshletMaterialSlot(slab, pageOffset, LoadPageHeader(slab, pageOffset).descriptorOffset,
        CLodVisibleClusterLocalMeshletIndex(packed));
    const ClodMeshTemplate meshTemplate = ClodLoadMeshTemplateForDraw(drawRecord);
    const uint palette = CLodPaletteIndexFromDescriptor(meshTemplate, transformIndex, descriptorWord);
    const uint row = ClodHostMaterialDataIndex(CLodResolveMaterialSlot(meshTemplate, palette));

    const BrMaterialRowRecord record = BrLoadMaterialRowRecord(row);
    const uint instance = record.binding.x;
    closedGates = record.closedGates;
    if (instance != 0u)
    {
        StructuredBuffer<uint4> rows = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::Rows)];
        const uint program = rows[instance - 1u].x;
        const uint group = program + 1u < groupWords ? groups[program + 1u] : 0u;
        if (group != 0u)
        {
            return group;
        }
    }
    return groups[0] != 0u && record.proxyRow != 0u ? groups[0] : 0u;
}

// Never exported: a root for the slot scan, so this library's descriptor slots hold every name a program's closest hit reads
// (the program libraries are compiled with this library's slot list).
struct PathTraceProgramSlotsParameters
{
    uint value;
};

[shader("callable")]
void PathTraceProgramSlots(inout PathTraceProgramSlotsParameters parameters)
{
    parameters.value = ResourceDescriptorIndex(Materials::Programs::Constants) + ResourceDescriptorIndex(Materials::Programs::Spans)
        + ResourceDescriptorIndex(Materials::Programs::DynamicOffsets) + ResourceDescriptorIndex(Materials::Programs::Dynamic)
        + ResourceDescriptorIndex(Materials::Programs::InstanceRecords) + ResourceDescriptorIndex(Materials::Programs::Footprints);
    // Only programs that transmit read the dielectric table (slabTableLoads.hlsli).
    parameters.value += ResourceDescriptorIndex(Materials::Slab::DielectricAlbedo);
    // The meshes' named geometry streams (OP8.3, BrMeshStreams.h), which a program's stream read looks up at a hit.
    parameters.value += OptionalResourceDescriptorIndex(Builtin::MaterialPrograms::MeshStreams);
    // What programs' providers read at a hit: the provider resource sets (OP8.2; the terrain program's surface nodes read the
    // terrain module's sampling resources), and CLod's normal spread, which the terrain's surface node applies
    // (TerrainHost/terrain_material_nodes.hlsli).
#if defined(MATERIALS_PROVIDER_RESOURCE_SLOTS)
    parameters.value += MaterialsProviderResourceSlotScan();
#endif
    ClodGeometrySample geo = (ClodGeometrySample)0;
    float roughness = 0.5f;
    float metallic = 0.0f;
    float noCoatRoughness = 0.0f;
    CLodApplyNormalSpread(geo, roughness, metallic, noCoatRoughness);
    parameters.value += uint(roughness + metallic);
}

[shader("raygeneration")]
void PathTraceRayGen()
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    StructuredBuffer<Camera> cameras = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::CameraBuffer)];
    const Camera camera = cameras[perFrame.mainCameraIndex];
    RaytracingAccelerationStructure scene = ResourceDescriptorHeap[CLOD_RT_SEC_TLAS_SRV];

    const uint flags = CLOD_RT_PT_FLAGS;
    const uint2 pixel = DispatchRaysIndex().xy;
    // Accumulating, the pixel's sample number seeds its random numbers, so the Nth accumulated image is the same whichever frame
    // accumulation started on, and two runs that stop at the same count (CLOD_RT_PT_SAMPLE_LIMIT) agree to the last bit the
    // scene's own determinism allows. Otherwise the frame number from the per-frame buffer, not CLOD_RT_SEC_FRAME:
    // PathTracePass is recorded ahead and kept (M6 step 9c).
    float4 history = 0.0f.xxxx;
    if ((flags & CLOD_RT_PT_FLAG_ACCUMULATE) != 0u) {
        // Alpha counts samples, so a moved camera restarts every pixel without any state on the CPU.
        RWTexture2D<float4> accumulation = ResourceDescriptorHeap[CLOD_RT_PT_ACCUMULATION_UAV];
        // The lens's focus moves without a rebuild (LensFocusPass, autofocus): it says when it moved.
        const bool still = (flags & CLOD_RT_PT_FLAG_RESTART_ACCUMULATION) == 0u
            && ((flags & CLOD_RT_PT_FLAG_LENS) == 0u || !LensFocusRestart())
            && all(camera.view[0] == camera.prevView[0]) && all(camera.view[1] == camera.prevView[1])
            && all(camera.view[2] == camera.prevView[2]) && all(camera.view[3] == camera.prevView[3]);
        history = still ? accumulation[pixel] : 0.0f.xxxx;
    }
    const bool accumulating = (flags & CLOD_RT_PT_FLAG_ACCUMULATE) != 0u;
    PathRng rng = PathRngCreate(pixel, accumulating ? 0u : perFrame.frameIndex, accumulating ? uint(history.a) : 0u);

    // Accumulating, every sample must land somewhere new in the pixel, and only this offset may move it: the camera has no
    // jitter then (Renderer::RunRenderResourceSyncStage).
    const float2 subpixel = (flags & CLOD_RT_PT_FLAG_ACCUMULATE) != 0u ? PathRngNext2(rng) : 0.5f.xx;
    RayDesc primary;
    float3 primaryWeight = 1.0f.xxx;
    bool lensBlocked = false;
    bool guidesOnly = false;
    if ((flags & CLOD_RT_PT_FLAG_LENS) != 0u) {
        // Through the physical lens (lensCamera.hlsli: its surfaces, or its polynomial). A pixel whose candidates the lens all
        // stops carries nothing, as it would on film: the pixel's average over samples is what vignetting looks like.
        const uint candidates = (flags & CLOD_RT_PT_FLAG_ACCUMULATE) != 0u ? PATH_TRACE_LENS_ACCUMULATE_CANDIDATES : PATH_TRACE_LENS_CANDIDATES;
        lensBlocked = !PathTraceLensCameraRay(camera, float2(pixel) + subpixel, float2(DispatchRaysDimensions().xy), candidates, rng, primary,
            primaryWeight);
        if (lensBlocked) {
            primary = CLodRtCameraRayAt(camera, float2(pixel) + subpixel, float2(DispatchRaysDimensions().xy));
            primaryWeight = 0.0f.xxx;
            // Ray Reconstruction reads the primary hit's guides. A blocked pixel that wrote the miss guides (projected depth 0)
            // told it the pixel was sky, at random a third of the pixels each frame, and its output came out 30% dark (0.71 of
            // the accumulated image on the lens chart). The pinhole ray's surface, at zero radiance, says it is dark here.
            // Accumulation has no guides to feed, so it writes the miss guides and traces nothing.
            guidesOnly = (flags & CLOD_RT_PT_FLAG_ACCUMULATE) == 0u;
            if (!guidesOnly) {
                PathTraceWritePrimaryMiss(pixel, primary.Direction, camera);
            }
        }
    }
    else {
        primary = CLodRtCameraRayAt(camera, float2(pixel) + subpixel, float2(DispatchRaysDimensions().xy));
    }

    RayDesc ray = primary;
    float3 radiance = 0.0f.xxx;
    float3 throughput = primaryWeight;
    float coneWidth = 0.0f;
    const float pixelSpread = CLodRtPixelConeSpread(camera, float(perFrame.screenResY));
    float coneSpread = pixelSpread;
    const uint maxBounces = lensBlocked ? (guidesOnly ? 1u : 0u) : CLOD_RT_PT_MAX_BOUNCES;
    // Pixel watch: the bounce that added most, and how the primary hit went.
    const bool watch = PathWatchEnabled();
    float watchTopLuminance = -1.0f;
    uint watchTopBounce = 0u;
    uint4 watchTopIds = 0u.xxxx;
    float3 watchTopEmitted = 0.0f.xxx;
    float3 watchTopDirect = 0.0f.xxx;
    float watchTopThroughput = 0.0f;
    bool watchHitSomething = false;
    float bsdfPdf = 0.0f;
#if SLAB_SURFACE_TRANSMISSION
    uint interiorDepth = 0u;
    float3 interiorSigmaA = 0.0f.xxx; // OP10.9: the entered volume's absorption (Beer-Lambert along the segments inside)
    float3 outerSigmaA = 0.0f.xxx;    // The absorption around that volume, when it lies inside another (a liquid in glass).
    float interiorIor = 1.0f;         // The IORs of the two media (1: air).
    float outerIor = 1.0f;
    float wavelength = 0.0f;          // OP10.9: the path's wavelength once a dispersive surface drew one
    // The subsurface random walk (OP10.6): inside a medium, each traced segment ends at a sampled scattering (a miss) or at the
    // surface (the exit, shaded by the closest hit). Its scatterings take no bounce: the entry, the walk and the exit are one.
    bool inWalk = false;
    uint walkScatters = 0u;
    float3 walkSigmaT = 0.0f.xxx;
    float3 walkSigmaS = 0.0f.xxx;
    float walkG = 0.0f;
    float3 walkP = 0.0f.xxx;
    // The hybrid (OP10.7): the probe's segment, its object and weight; the traced branch's cap.
    bool walkProbe = false;
    bool walkTracedOnly = false;
    uint walkInstance = 0u;
    float3 walkEntry = 0.0f.xxx;
    float3 walkFrameN = 0.0f.xxx;
    float3 walkFrameT = 0.0f.xxx;
    float3 walkFrameB = 0.0f.xxx;
    float3 walkQ = 0.0f.xxx;
    float3 walkProfileD = 0.0f.xxx;
    float3 walkProfileEnergy = 0.0f.xxx;
    float walkMultipleP = 1.0f;
#endif
    uint freeCrossings = 0u; // Hits that took no bounce (PATH_TRACE_INTERIOR_FREE).
    float reflectionDistance = camera.zFar; // How far the ray from the primary surface went; far when none was traced or it hit nothing.
    for (uint bounce = 0u; bounce < maxBounces + freeCrossings;) {
        PathTracePayload payload = (PathTracePayload)0;
        payload.rngState = rng.state;
        payload.rngIncrement = rng.increment;
        payload.coneWidth = coneWidth;
        payload.coneSpread = coneSpread;
        payload.alphaConeSpread = pixelSpread;
        payload.bounce = bounce;
        payload.bsdfPdf = bsdfPdf;
#if SLAB_SURFACE_TRANSMISSION
        payload.wavelength = wavelength;
        payload.medium = inWalk ? 0u.xxxx : uint4(asuint(interiorIor), asuint(outerIor), 0u, 0u);
#endif
#if SLAB_SURFACE_TRANSMISSION
        payload.interiorEvent = (inWalk ? (PATH_TRACE_INTERIOR_WALK | (walkProbe ? PATH_TRACE_INTERIOR_PROBE : 0u)) : 0u)
            | (freeCrossings << PATH_TRACE_INTERIOR_CROSSINGS_SHIFT);
#endif

        const uint twoStateFlag = bounce == 0u ? CLOD_RT_PT_FLAG_OMM_2_STATE_PRIMARY : CLOD_RT_PT_FLAG_OMM_2_STATE_SECONDARY;
        const uint ommFlags = (CLOD_RT_PT_FLAGS & twoStateFlag) != 0u ? RAY_FLAG_FORCE_OMM_2_STATE : 0u;
#if SLAB_SURFACE_TRANSMISSION
        // Inside an object the ray leaves through a back face. The hybrid's probe comes from outside.
        const uint cullFlags = (interiorDepth > 0u || inWalk) && !walkProbe ? 0u : RAY_FLAG_CULL_BACK_FACING_TRIANGLES;
#else
        const uint cullFlags = RAY_FLAG_CULL_BACK_FACING_TRIANGLES;
#endif
        dx::HitObject hit = dx::HitObject::TraceRay(scene, cullFlags | ommFlags, 0xFFu, 0u, 1u, 0u, ray, payload);
        // A hit on a material that renders through a program shades in the program's hit group.
        uint closedGates = 0u;
        if (hit.IsHit() && hit.GetShaderTableIndex() == 0u) {
            const uint programGroup = PathTraceProgramGroup(hit.GetInstanceID(), hit.GetInstanceIndex(), hit.GetClusterID(), closedGates);
            if (programGroup != 0u) {
                hit.SetShaderTableIndex(programGroup);
            }
        }
#if SLAB_SURFACE_TRANSMISSION
        // The hybrid's probe exits only on the object it entered: another object's surface (or none) ends the path.
        if (walkProbe && (!hit.IsHit() || hit.GetInstanceIndex() != walkInstance)) {
            break;
        }
#endif
        const bool reorder = (flags & (bounce == 0u ? CLOD_RT_PT_FLAG_REORDER_PRIMARY : CLOD_RT_PT_FLAG_REORDER_SECONDARY)) != 0u;
        if (reorder) {
            // After the hit group, the generated code's path (the gates the material closes, D193 (b): one program's hits that skip
            // different layers sort apart), then rays heading the same way, which are likely to touch the same memory next.
            const uint octant = (ray.Direction.x < 0.0f ? 1u : 0u) | (ray.Direction.y < 0.0f ? 2u : 0u) | (ray.Direction.z < 0.0f ? 4u : 0u);
            dx::MaybeReorderThread(hit, ((closedGates & 0xFFu) << 3u) | octant, 11u);
        }
        dx::HitObject::Invoke(hit, payload);

        rng.state = payload.rngState;
        rng.increment = payload.rngIncrement;
#if SLAB_SURFACE_TRANSMISSION
        const bool walkSegment = inWalk; // inside a medium: not a surface the guides describe
#else
        const bool walkSegment = false;
#endif
        if (bounce == 0u && !walkSegment && payload.hitT == PATH_TRACE_HIT_UNRESOLVED) {
            // Nothing is shaded here, so the guides say so, as for the sky.
            PathTraceWritePrimaryMiss(pixel, ray.Direction, camera);
        }
        if (bounce == 1u && !walkSegment && hit.IsHit()) {
            reflectionDistance = hit.GetRayTCurrent();
        }
#if SLAB_SURFACE_TRANSMISSION
        wavelength = payload.wavelength;
        // Beer-Lambert through the entered volume (OP10.9): the segment to this hit, before anything found here counts.
        if (interiorDepth > 0u && !inWalk && hit.IsHit() && any(interiorSigmaA > 0.0f)) {
            throughput *= exp(-interiorSigmaA * hit.GetRayTCurrent());
        }
        if (walkProbe) {
#if PATH_TRACE_SUBSURFACE
            // The probe's exit x: the profile at |x - p| over the three projections' density there.
            SlabSubsurfaceProfile profile;
            profile.d = walkProfileD;
            profile.energy = walkProfileEnergy;
            const float3 offset = ray.Origin + ray.Direction * asfloat(payload.medium.x) - walkEntry;
            throughput *= SlabSubsurfaceProbeWeight(offset, PathTraceUnpackDirection(payload.medium.y), walkFrameN, walkFrameT, walkFrameB,
                profile, walkQ) / walkMultipleP;
#endif
            inWalk = false;
            walkProbe = false;
        }
        else if (inWalk) {
            if (!hit.IsHit()) {
                // A scattering at the segment's end: sigma_s T(t) over the flight's density, one-sample spectral MIS.
                const float3 transmittance = exp(-walkSigmaT * ray.TMax);
                throughput *= walkSigmaS * transmittance / max(dot(walkP, walkSigmaT * transmittance), 1.0e-30f);
                ++walkScatters;
                if (walkTracedOnly && walkScatters >= 2u) {
                    break; // the hybrid's traced branch: orders 2 and up are the profile's
                }
                const float survival = min(1.0f, max(throughput.x, max(throughput.y, throughput.z)));
                if (walkScatters >= PATH_TRACE_WALK_MAX_SCATTERS || !(survival > 0.0f)) {
                    break;
                }
                if (survival < 0.05f) {
                    if (PathRngNext1(rng) >= survival) {
                        break;
                    }
                    throughput /= survival;
                }
                ray.Origin += ray.Direction * ray.TMax;
                ray.Direction = PathTraceSampleHg(ray.Direction, walkG, PathRngNext2(rng));
                ray.TMax = PathTraceWalkDistance(walkSigmaT, throughput, rng, walkP);
                continue;
            }
            // The exit, at the hit's distance: T(d) over the probability of flying past it.
            const float3 transmittance = exp(-walkSigmaT * asfloat(payload.medium.x));
            throughput *= transmittance / max(dot(walkP, transmittance), 1.0e-30f);
            inWalk = false;
        }
#endif
        bsdfPdf = payload.bsdfPdf;

        float3 contribution = payload.emitted;
        bool watchShadowVisible = false;
        if (payload.shadowTMax > 0.0f && PATH_TRACE_EXPERIMENT != 2 && !guidesOnly) {
            RayDesc shadowRay;
            shadowRay.Origin = payload.nextOrigin;
#if SLAB_SURFACE_TRANSMISSION
            shadowRay.Origin = (payload.interiorEvent & PATH_TRACE_INTERIOR_SHADOW_THROUGH) != 0u ? payload.throughOrigin : shadowRay.Origin;
#endif
            shadowRay.Direction = PathTraceUnpackDirection(payload.shadowDirection);
            shadowRay.TMin = 0.0f;
            shadowRay.TMax = payload.shadowTMax;
            const uint shadowOmmFlags = (CLOD_RT_PT_FLAGS & CLOD_RT_PT_FLAG_OMM_2_STATE_SECONDARY) != 0u ? RAY_FLAG_FORCE_OMM_2_STATE : 0u;
            // Inline, with alpha candidates tested here: through TraceRay, each one called the shadow any-hit through the shader
            // table, which measured 0.6 ms slower of 14.8 at the saved camera. The shadow hit group and miss shader stay in the
            // table only so a radiance group's index keeps its meaning.
            // 3: RAYQUERY_FLAG_ALLOW_OPACITY_MICROMAPS | RAYQUERY_FLAG_ALLOW_CLUSTERED_GEOMETRY.
            // A blended hit (D166) passes its uncovered share: what its covered share transmits is the closest hit's to sample, as
            // for every other transmitting surface (OP10.9), so the shadow ray does not count it. A thin sheet's unscattered light keeps its
            // direction, so the light sample finds it too: the shadow ray carries it, and the path that goes straight on
            // (PathTracePassStraight) shares it by the density of the last scattering.
            RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES, 3> shadowQuery;
            shadowQuery.TraceRayInline(scene, shadowOmmFlags, 0xFFu, shadowRay);
            float3 shadowThrough = 1.0f.xxx;
            while (shadowQuery.Proceed()) {
                if (shadowQuery.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
                    StructuredBuffer<CLodRtClasInfo> clasInfo = ResourceDescriptorHeap[CLOD_RT_SEC_CLAS_INFO_SRV];
                    if (PathTraceSkipAlphaTest(shadowQuery.CandidateInstanceID())) {
                        shadowQuery.CommitNonOpaqueTriangleHit();
                        continue;
                    }
                    const CLodRtCandidateThrough through = CLodRtCandidateThroughOf(clasInfo, shadowQuery.CandidateInstanceID(),
                        shadowQuery.CandidateInstanceIndex(), shadowQuery.CandidateClusterID(), shadowQuery.CandidatePrimitiveIndex(),
                        shadowQuery.CandidateTriangleBarycentrics(), shadowRay.Direction, shadowQuery.CandidateTriangleRayT(), pixelSpread, false);
                    if (through.translucent) {
                        shadowThrough *= through.translucency.straight ? CLodRtTranslucencyThrough(through.translucency)
                            : (1.0f - through.translucency.opacity).xxx;
                    }
                    if (through.translucent ? all(shadowThrough <= 0.0f) : !through.transparent) {
                        shadowQuery.CommitNonOpaqueTriangleHit();
                    }
                }
            }
            if (shadowQuery.CommittedStatus() == COMMITTED_NOTHING) {
                contribution += payload.unoccluded * shadowThrough;
                watchShadowVisible = true;
            }
        }
        if (watch && hit.IsHit()) {
            const uint4 ids = uint4(hit.GetInstanceID(), hit.GetInstanceIndex(), 0xFFFFFFFFu, hit.GetPrimitiveIndex());
            if (bounce == 0u) {
                watchHitSomething = true;
            }
            const float added = PathTraceLuminance(contribution * throughput);
            if (added > watchTopLuminance) {
                watchTopLuminance = added;
                watchTopBounce = bounce;
                watchTopIds = ids;
                watchTopEmitted = payload.emitted * throughput;
                watchTopDirect = watchShadowVisible ? payload.unoccluded * throughput : 0.0f.xxx;
                watchTopThroughput = PathTraceLuminance(throughput);
            }
        }
        contribution *= throughput;
        // Without a denoiser, one sample of a rare bright path would stay on screen for hundreds of frames.
        if ((flags & CLOD_RT_PT_FLAG_FIREFLY_CLAMP) != 0u && bounce > 0u) {
            const float luminance = PathTraceLuminance(contribution);
            if (luminance > 100.0f) {
                contribution *= 100.0f / luminance;
            }
        }
        radiance += contribution;

        if (payload.hitT < 0.0f || PATH_TRACE_EXPERIMENT == 4) {
            break;
        }
        throughput *= payload.weight;
        if ((flags & CLOD_RT_PT_FLAG_ROULETTE) != 0u && bounce > 1u) {
            const float survival = min(0.95f, PathTraceLuminance(throughput));
            if (PathRngNext1(rng) >= survival) {
                break;
            }
            throughput /= survival;
        }
        ray.Origin = payload.nextOrigin;
#if SLAB_SURFACE_TRANSMISSION
        if ((payload.interiorEvent & PATH_TRACE_INTERIOR_FREE) != 0u && !guidesOnly) {
            ++freeCrossings;
            if (freeCrossings > PATH_TRACE_FREE_CROSSINGS_SURE) {
                const float survival = min(0.95f, max(throughput.x, max(throughput.y, throughput.z)));
                if (PathRngNext1(rng) >= survival) {
                    break;
                }
                throughput /= survival;
            }
        }
        if ((payload.interiorEvent & PATH_TRACE_INTERIOR_THIN) != 0u) {
            ray.Origin = payload.throughOrigin;
        }
        if ((payload.interiorEvent & (PATH_TRACE_INTERIOR_ENTER | PATH_TRACE_INTERIOR_EXIT)) != 0u) {
            ray.Origin = payload.throughOrigin;
            interiorDepth = (payload.interiorEvent & PATH_TRACE_INTERIOR_ENTER) != 0u ? min(interiorDepth + 1u, PATH_TRACE_INTERIOR_MAX_DEPTH)
                                                                                     : (interiorDepth > 0u ? interiorDepth - 1u : 0u);
            // The volume of the crossed surface; none absorbs nothing.
            float3 crossedSigmaA = 0.0f.xxx;
            float crossedIor = 1.0f;
            if ((payload.interiorEvent & PATH_TRACE_INTERIOR_ABSORB) != 0u) {
                float3 sigmaS;
                float g;
                PathTraceDecodeMedium(payload.medium, crossedSigmaA, sigmaS, g);
                crossedSigmaA *= asfloat(payload.medium.x); // the slot's strength (PathTraceFindVolume)
                crossedIor = asfloat(payload.medium.w);
            }
            if ((payload.interiorEvent & PATH_TRACE_INTERIOR_ENTER) != 0u) {
                outerSigmaA = interiorSigmaA;
                interiorSigmaA = crossedSigmaA;
                outerIor = interiorIor;
                interiorIor = crossedIor;
            }
            else {
                // Back to the surrounding medium. Where the two objects overlap, the surrounding one may be the one that ends here.
                if (!(PathTraceSameMedium(crossedSigmaA, crossedIor, outerSigmaA, outerIor)
                        && !PathTraceSameMedium(crossedSigmaA, crossedIor, interiorSigmaA, interiorIor))) {
                    interiorSigmaA = outerSigmaA;
                    interiorIor = outerIor;
                }
                outerSigmaA = 0.0f.xxx;
                outerIor = 1.0f;
                if (interiorDepth == 0u) {
                    interiorSigmaA = 0.0f.xxx;
                    interiorIor = 1.0f;
                }
            }
        }
#endif
        ray.Direction = PathTraceUnpackDirection(payload.nextDirection);
        ray.TMin = 0.0f;
        ray.TMax = 1e20f;
        coneWidth = payload.coneWidth;
        coneSpread = payload.coneSpread;
#if SLAB_SURFACE_TRANSMISSION
        if ((payload.interiorEvent & PATH_TRACE_INTERIOR_SUBSURFACE) != 0u) {
            // Into the medium (OP10.6): the walk starts across the surface; this bounce goes on until it exits.
            float3 sigmaA;
            PathTraceDecodeMedium(payload.medium, sigmaA, walkSigmaS, walkG);
            walkSigmaT = sigmaA + walkSigmaS;
            if (!all(walkSigmaT > 0.0f)) {
                break;
            }
            ray.Origin = payload.throughOrigin;
            inWalk = true;
            walkScatters = 0u;
            walkProbe = false;
            walkTracedOnly = false;
#if PATH_TRACE_SUBSURFACE
            if ((CLOD_RT_PT_FLAGS & PATH_TRACE_FLAG_SUBSURFACE_WALK) == 0u) {
                // The hybrid (OP10.7). The entry's outward normal: the reflection's spawn point sits along it outside, the walk's start
                // inside (PathTraceShadeForm and the entry in the closest hit), centimetres apart.
                const SlabSubsurfaceProfile profile = SlabSubsurfaceMultipleProfile(walkSigmaS, walkSigmaT, walkG);
                const float3 albedo = SlabSubsurfaceMultipleScatteringAlbedo(walkSigmaS / walkSigmaT, walkG);
                const float multipleP = SlabSubsurfaceMultipleBranchProbability(throughput, profile, albedo);
                if (PathRngNext1(rng) < multipleP) {
                    walkFrameN = normalize(payload.nextOrigin - payload.throughOrigin);
                    PathTraceBasis(walkFrameN, walkFrameT, walkFrameB);
                    walkEntry = payload.throughOrigin;
                    const float3 positive = max(throughput * profile.energy, 0.0f.xxx);
                    const float sum = positive.x + positive.y + positive.z;
                    walkQ = sum > 0.0f ? positive / sum : (1.0f / 3.0f).xxx;
                    const float u = PathRngNext1(rng);
                    const float d = u < walkQ.x ? profile.d.x : (u < walkQ.x + walkQ.y ? profile.d.y : profile.d.z);
                    const float r = SlabSubsurfaceSampleRadius(d, PathRngNext2(rng));
                    const float2 axisAndAngle = PathRngNext2(rng);
                    const float phi = 6.28318530718f * axisAndAngle.y;
                    // The axis (SLAB_SUBSURFACE_PROBE_AXIS_N, then t and b) and the plane across it.
                    float3 axis = walkFrameN, across0 = walkFrameT, across1 = walkFrameB;
                    if (axisAndAngle.x >= SLAB_SUBSURFACE_PROBE_AXIS_N) {
                        const bool tangent = axisAndAngle.x < 0.5f * (1.0f + SLAB_SUBSURFACE_PROBE_AXIS_N);
                        axis = tangent ? walkFrameT : walkFrameB;
                        across0 = tangent ? walkFrameB : walkFrameN;
                        across1 = tangent ? walkFrameN : walkFrameT;
                    }
                    const float height = r + 1.0e-3f;
                    ray.Origin = walkEntry + (across0 * cos(phi) + across1 * sin(phi)) * r + axis * height;
                    ray.Direction = -axis;
                    ray.TMax = 2.0f * height;
                    walkProfileD = profile.d;
                    walkProfileEnergy = profile.energy;
                    walkMultipleP = multipleP;
                    walkProbe = true;
                    walkInstance = hit.GetInstanceIndex();
                    continue;
                }
                throughput /= 1.0f - multipleP;
                walkTracedOnly = true;
            }
#endif
            ray.TMax = PathTraceWalkDistance(walkSigmaT, throughput, rng, walkP);
            continue;
        }
#endif
        ++bounce;
    }

    if (CLOD_RT_PT_SPECULAR_HIT_UAV != CLOD_RT_PT_NO_DESCRIPTOR) {
        // Written here for every pixel, however its path ended: the texture shares its memory with others and no pass clears it.
        RWTexture2D<float> specularHit = ResourceDescriptorHeap[CLOD_RT_PT_SPECULAR_HIT_UAV];
        specularHit[pixel] = reflectionDistance;
    }
    if (any(isnan(radiance)) || any(isinf(radiance))) {
        radiance = 0.0f.xxx;
        if (watch) PathWatchCount(CLOD_RT_WATCH_NON_FINITE);
    }
    if (watch && watchHitSomething) {
        const float luminance = PathTraceLuminance(radiance);
        if (luminance > 1.0f) {
            PathWatchMaxLuminance(luminance); // Only bright pixels contend for the word.
        }
        if (luminance > asfloat(CLOD_RT_PT_WATCH_BRIGHT)) {
            PathWatchRecord(CLOD_RT_WATCH_BRIGHT_PIXEL, watchTopBounce, 0u, pixel, watchTopIds, asuint(watchTopThroughput),
                asuint(radiance), asuint(watchTopEmitted), asuint(watchTopDirect));
        }
    }

    RWTexture2D<float4> output = ResourceDescriptorHeap[CLOD_RT_SEC_OUTPUT_UAV];
    if ((flags & CLOD_RT_PT_FLAG_ACCUMULATE) != 0u) {
        RWTexture2D<float4> accumulation = ResourceDescriptorHeap[CLOD_RT_PT_ACCUMULATION_UAV];
        if (CLOD_RT_PT_SAMPLE_LIMIT != 0u && history.a >= float(CLOD_RT_PT_SAMPLE_LIMIT)) {
            // Full: the image stays as it is (the guides above are still written for whoever reads them).
            output[pixel] = float4(history.rgb, 1.0f);
            return;
        }
        const float samples = history.a + 1.0f;
        const float3 average = lerp(history.rgb, radiance, 1.0f / samples);
        accumulation[pixel] = float4(average, samples);
        output[pixel] = float4(average, 1.0f);
    }
    else {
        output[pixel] = float4(radiance, 1.0f);
    }
}

[shader("miss")]
void PathTraceRadianceMiss(inout PathTracePayload payload)
{
    payload.hitT = -1.0f;
#if SLAB_SURFACE_TRANSMISSION
    if ((payload.interiorEvent & PATH_TRACE_INTERIOR_WALK) != 0u) {
        return; // a walk's segment that ends inside the medium: a scattering, not the sky (ray generation)
    }
#endif
    // The environment as it is, its own sun included, and the sun light's disc: both are also sampled as lights at the hit
    // before (PathSampleOneLight), and the two strategies are weighted against each other (BF-11).
    payload.emitted = PathMissRadiance(WorldRayDirection(), payload.bounce > 0u ? payload.bsdfPdf : 0.0f,
        (CLOD_RT_PT_FLAGS & CLOD_RT_PT_FLAG_SUN_ONLY) == 0u);
    if (payload.bounce == 0u) {
        ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
        StructuredBuffer<Camera> cameras = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::CameraBuffer)];
        PathTraceWritePrimaryMiss(DispatchRaysIndex().xy, WorldRayDirection(), cameras[perFrame.mainCameraIndex]);
    }
}

[shader("miss")]
void PathTraceShadowMiss(inout PathTraceShadowPayload payload)
{
    payload.occluded = 0.0f;
}

#endif // !PATH_TRACE_PROGRAM

// The primary hit's guides (DLSS-RR, the denoisers), projected as raster storage projects a form (D6, plan P4.7):
// NormalRoughness is the guide closure's (the coat's on a coated surface), the albedos its directional albedo summed over
// closures through their transfers (PathBsdfDirectionalAlbedo: diffuse into base colour, specular into specular albedo).
void PathTraceWritePrimarySurface(uint2 pixel, float2 motionVector, float3 worldPosition, PathBsdfContext context)
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    StructuredBuffer<Camera> cameras = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::CameraBuffer)];
    const Camera camera = cameras[perFrame.mainCameraIndex];

    const SlabSurfaceResponse slabAlbedo = PathBsdfDirectionalAlbedo(context);
    RWTexture2D<float4> baseColor = ResourceDescriptorHeap[CLOD_RT_PT_BASE_COLOR_UAV];
    baseColor[pixel] = float4(saturate(slabAlbedo.diffuse), 1.0f);
    RWTexture2D<float4> normalRoughness = ResourceDescriptorHeap[CLOD_RT_PT_NORMAL_ROUGHNESS_UAV];
    normalRoughness[pixel] = float4(context.guideNormal, saturate(context.guideRoughness));
    RWTexture2D<float2> motion = ResourceDescriptorHeap[CLOD_RT_PT_MOTION_UAV];
    if ((CLOD_RT_PT_FLAGS & CLOD_RT_PT_FLAG_LENS) != 0u) {
        // The previous view-space direction from pinhole motion (which carries object motion), then both through the lens.
        const float3 currentView = mul(float4(worldPosition, 1.0f), camera.view).xyz;
        const float4 currentClip = mul(float4(currentView, 1.0f), camera.unjitteredProjection);
        const float2 previousNdc = currentClip.xy / max(abs(currentClip.w), 1e-6f) - motionVector;
        const float3 previousView = float3(previousNdc.x / camera.prevUnjitteredProjection[0][0], previousNdc.y / camera.prevUnjitteredProjection[1][1], -1.0f);
        motion[pixel] = PathTraceLensMotion(camera, currentView, previousView);
    }
    else {
        motion[pixel] = motionVector;
    }

    // The same reverse-Z value raster's depth copy writes, from view depth.
    const float viewDepth = -mul(float4(worldPosition, 1.0f), camera.view).z;
    RWTexture2D<float> projectedDepth = ResourceDescriptorHeap[CLOD_RT_PT_PROJECTED_DEPTH_UAV];
    projectedDepth[pixel] = -camera.unjitteredProjection[2][2] + camera.unjitteredProjection[3][2] / max(viewDepth, 1e-4f);

    if (CLOD_RT_PT_SPECULAR_ALBEDO_UAV != CLOD_RT_PT_NO_DESCRIPTOR) {
        RWTexture2D<float4> specularAlbedo = ResourceDescriptorHeap[CLOD_RT_PT_SPECULAR_ALBEDO_UAV];
        specularAlbedo[pixel] = float4(saturate(slabAlbedo.specular), 1.0f);
    }
}

// 1 in a program with a thin sheet alone (materialKernel.hlsli): its hits also go straight on (PathTracePassStraight).
#if defined(PATH_TRACE_PROGRAM) && SLAB_SURFACE_TRANSMISSION
#if MATERIALS_KERNEL_THIN_SHEETS
#define PATH_TRACE_SHEETS 1
#endif
#endif
#ifndef PATH_TRACE_SHEETS
#define PATH_TRACE_SHEETS 0
#endif

#if PATH_TRACE_SHEETS
static bool g_pathTraceWentStraight = false; // this hit's next ray goes straight on
// The next ray goes on through a thin sheet as it came, `weight` of it left. It keeps the last scattering's density, which a miss
// weighs against that vertex's light sample: the shadow ray crosses the sheet too. Where it does not (shadowed: the row's rays stop at
// the surface), the path alone finds the light, so its density outweighs the sample's. It takes no bounce while crossings are left.
void PathTracePassStraight(inout PathTracePayload payload, float3 weight, float3 rayDirection, float t, float coneWidth, bool shadowed,
    bool freeCrossing, uint closedWallEvent)
{
    g_pathTraceWentStraight = true;
    payload.hitT = t;
    payload.weight = weight;
    payload.bsdfPdf = shadowed && payload.bsdfPdf > 0.0f ? 1.0e30f : payload.bsdfPdf;
    payload.nextDirection = PathTracePackDirection(rayDirection);
    payload.interiorEvent |= PATH_TRACE_INTERIOR_THIN | closedWallEvent | (freeCrossing ? PATH_TRACE_INTERIOR_FREE : 0u);
    payload.coneWidth = coneWidth;
}
#endif

// A hit's form shaded: the primary hit's guides, its emission, one light sample (with the shadow ray ray generation traces) and
// one BSDF sample for the next ray. Both kinds of closest hit end here. motionVector is the primary hit's; lobeSpread is what the
// sampled lobe adds to the cone's spread. sheetsShadowed: shadow rays stop at the material's thin sheets. Returns the light sample, for
// the pixel watch.
PathLightSample PathTraceShadeForm(inout PathTracePayload payload, PathBsdfContext context, float3 position, float t, float3 rayDirection,
    float3 geometricNormalWS, float2 motionVector, float coneWidth, float lobeSpread, uint closedWallEvent, bool sheetsShadowed)
{
    const bool isPrimary = payload.bounce == 0u;
    if (isPrimary) {
        PathTraceWritePrimarySurface(DispatchRaysIndex().xy, motionVector, position, context);
    }

    PathRng rng;
    rng.state = payload.rngState;
    rng.increment = payload.rngIncrement;

    if ((CLOD_RT_PT_FLAGS & CLOD_RT_PT_FLAG_SUN_ONLY) == 0u) {
        payload.emitted = context.emission;
    }

    // Spawn on the side the ray arrived from, far enough to clear float error at this distance from the origin.
    const float3 facingNormal = dot(geometricNormalWS, -rayDirection) >= 0.0f ? geometricNormalWS : -geometricNormalWS;
    const float magnitude = max(abs(position.x), max(abs(position.y), abs(position.z)));
    payload.nextOrigin = position + facingNormal * max(1e-3f, magnitude * 3e-7f);
#if PATH_TRACE_PAYLOAD_INTERIOR
    const uint freeCrossings = payload.interiorEvent >> PATH_TRACE_INTERIOR_CROSSINGS_SHIFT;
#else
    const uint freeCrossings = 0u;
#endif
    const bool bouncesLeft = PathTraceBouncesLeft(payload.bounce, freeCrossings);
#if SLAB_SURFACE_TRANSMISSION
    // The directions whose ray takes no bounce (PATH_TRACE_INTERIOR_FREE): across a specularly transmitting surface, and every one
    // from inside a thick object.
    const bool freeThrough = freeCrossings < PATH_TRACE_MAX_FREE_CROSSINGS && PathTraceSpecularTransmission(context.lit);
    const bool freeInside = freeThrough && g_SlabTransmissionInside && !PathTraceThinTransmission(context.lit);
    // A ray that crosses the surface (a transmission lobe's) spawns on the far side (OP10.4).
    payload.throughOrigin = position - facingNormal * max(1e-3f, magnitude * 3e-7f);
    payload.interiorEvent = 0u;
#endif

    // The share of the hits that go straight on, by luminance against what the lobes scatter; the lobes take the rest.
    float straightProbability = 0.0f;
#if PATH_TRACE_SHEETS
    const float3 straight = MaterialsLightingSheetsThrough(context.lit, context.viewDir);
    const float straightLuminance = PathTraceLuminance(straight);
    [branch]
    if (straightLuminance > 0.0f) {
        const SlabSurfaceResponse scattered = PathBsdfDirectionalAlbedo(context);
        const bool lobes = any(context.lobeProbabilities > 0.0f);
        const float scatteredLuminance = lobes ? max(PathTraceLuminance(scattered.specular + scattered.diffuse + scattered.transmission), 0.0f) : 0.0f;
        straightProbability = straightLuminance / (straightLuminance + scatteredLuminance);
    }
    const bool goesStraight = straightProbability > 0.0f && PathRngNext1(rng) < straightProbability;
    const bool straightFree = freeCrossings < PATH_TRACE_MAX_FREE_CROSSINGS;
#endif

    // A form with no lobe to sample (glTF's unlit program: every BSDF input a literal zero) ends its path here, with its emission
    // and nothing else: it reflects no light, so the light sample would add nothing either. A workaround (OP10.5, W197; D140 for
    // the cause): with the transmission lobe compiled in, that program's closest hit hung the GPU (DXGI device hung, inside
    // PathTracePass's dispatch) when it went on to the light sample's BSDF terms or to PathBsdfSample; ending before both does not.
    [branch]
    if (all(context.lobeProbabilities == 0.0f)) {
        payload.hitT = -1.0f;
#if PATH_TRACE_SHEETS
        if (goesStraight) {
            PathTracePassStraight(payload, straight / straightProbability, rayDirection, t, coneWidth, sheetsShadowed, straightFree, closedWallEvent);
        }
        payload.rngState = rng.state;
        payload.rngIncrement = rng.increment;
#endif
        return (PathLightSample)0;
    }
    const bool environmentLit = (CLOD_RT_PT_FLAGS & CLOD_RT_PT_FLAG_SUN_ONLY) == 0u;
    PathLightSample light = PathSampleOneLight(position, environmentLit, rng);
    if (!environmentLit && light.distance < 1e29f) {
        light.valid = false;
    }
    if (light.valid) {
        // A light a BSDF ray can also find shares it with that ray (PathMissRadiance), by the balance heuristic. After the
        // last bounce no BSDF ray is traced, so the light sample takes it all.
        float misWeight = 1.0f;
        bool rayFindsLight = bouncesLeft;
#if SLAB_SURFACE_TRANSMISSION
        rayFindsLight = rayFindsLight || freeInside || (freeThrough && dot(facingNormal, light.direction) < 0.0f);
#endif
        if (light.lightPdf > 0.0f && rayFindsLight) {
            misWeight = light.lightPdf / (light.lightPdf + (1.0f - straightProbability) * PathBsdfPdf(context, light.direction));
        }
        const float3 unoccluded = PathBsdfEval(context, light.direction) * light.radiance / light.pdf * misWeight;
        if (any(unoccluded > 0.0f)) {
            payload.unoccluded = unoccluded;
            payload.shadowDirection = PathTracePackDirection(light.direction);
            payload.shadowTMax = light.distance;
#if SLAB_SURFACE_TRANSMISSION
            payload.interiorEvent |= dot(facingNormal, light.direction) < 0.0f ? PATH_TRACE_INTERIOR_SHADOW_THROUGH : 0u;
#endif
        }
    }

#if PATH_TRACE_SHEETS
    [branch]
    if (goesStraight) {
        PathTracePassStraight(payload, straight / straightProbability, rayDirection, t, coneWidth, sheetsShadowed, straightFree, closedWallEvent);
        payload.rngState = rng.state;
        payload.rngIncrement = rng.increment;
        return light;
    }
#endif
    float3 nextDirection;
    float pdf;
    float3 weight;
    if (PathBsdfSample(context, rng, nextDirection, pdf, weight)) {
        payload.hitT = t;
        payload.bsdfPdf = pdf * (1.0f - straightProbability);
        payload.weight = weight / (1.0f - straightProbability);
        payload.nextDirection = PathTracePackDirection(nextDirection);
#if SLAB_SURFACE_TRANSMISSION
        if (freeInside || (freeThrough && dot(facingNormal, nextDirection) < 0.0f)) {
            payload.interiorEvent |= PATH_TRACE_INTERIOR_FREE;
        }
        if (dot(facingNormal, nextDirection) < 0.0f) {
            // Through the surface: across a thin wall (OP10.5), or into the object from its front side, out of it from its back.
            payload.interiorEvent |= PathTraceThinTransmission(context.lit) ? PATH_TRACE_INTERIOR_THIN | closedWallEvent
                : (dot(geometricNormalWS, -rayDirection) >= 0.0f ? PATH_TRACE_INTERIOR_ENTER : PATH_TRACE_INTERIOR_EXIT);
        }
#endif
        payload.coneWidth = coneWidth;
        // The lobe's own spread on top of the ray's: its alpha, the square of the perceptual roughness. A rough enough lobe has no use
        // for a sharp texture sample, a near mirror shows its textures sharp.
        payload.coneSpread += lobeSpread;
    }
    else {
        payload.hitT = -1.0f;
    }

    payload.rngState = rng.state;
    payload.rngIncrement = rng.increment;

    return light;
}

#if SLAB_SURFACE_TRANSMISSION
// A random walk's exit (OP10.6): the segment that ray generation traced from inside the medium hit the surface. Diffuse
// transmission out, f = (1 - E(mu_l)) / (1 - E_avg) / pi on the outer side (E the subsurface closure's specular albedo; 1 without
// one), which transmits all of the energy: a light sample from the outer side and a cosine sample for the next ray. No emission,
// no guides (the path's primary hit wrote them).
void PathTraceShadeWalkExit(inout PathTracePayload payload, PathBsdfContext context, bool subsurface, uint closure, float3 position, float t,
    float3 rayDirection, float3 geometricNormalWS, float coneWidth)
{
    PathRng rng;
    rng.state = payload.rngState;
    rng.increment = payload.rngIncrement;
    payload.emitted = 0.0f.xxx;
    const bool probe = (payload.interiorEvent & PATH_TRACE_INTERIOR_PROBE) != 0u;
    const bool bouncesLeft = PathTraceBouncesLeft(payload.bounce, payload.interiorEvent >> PATH_TRACE_INTERIOR_CROSSINGS_SHIFT);
    payload.interiorEvent = 0u;
    payload.medium = uint4(asuint(t), PathTracePackDirection(geometricNormalWS), 0u, 0u);
    // A walk's segment arrives from inside (outward along the ray); the hybrid's probe from outside (outward against it).
    const bool along = dot(geometricNormalWS, rayDirection) >= 0.0f;
    const float3 outward = along != probe ? geometricNormalWS : -geometricNormalWS;
    const float magnitude = max(abs(position.x), max(abs(position.y), abs(position.z)));
    // As close as the walk's entry: both rays from here move away from the face, so only float error could make them hit it.
    payload.nextOrigin = position + outward * max(1.0e-4f, magnitude * 3e-7f);
    payload.throughOrigin = payload.nextOrigin;
    SlabSurfaceClosure exitClosure = context.lit.closures[0];
    [unroll]
    for (uint i = 1u; i < MATERIALS_LIGHTING_MAX_CLOSURES; ++i) {
        if (i == closure) {
            exitClosure = context.lit.closures[i];
        }
    }
    const bool scaled = subsurface && exitClosure.kind == SLAB_CLOSURE_KIND_SLAB;
#if PATH_TRACE_SUBSURFACE
#define PATH_TRACE_EXIT_FACTOR(mu) (scaled ? PathTraceSubsurfaceExitFactor(exitClosure, (mu)) : 1.0f.xxx)
#else
#define PATH_TRACE_EXIT_FACTOR(mu) 1.0f.xxx
#endif
    const bool environmentLit = (CLOD_RT_PT_FLAGS & CLOD_RT_PT_FLAG_SUN_ONLY) == 0u;
    PathLightSample light = PathSampleOneLight(payload.nextOrigin, environmentLit, rng);
    if (!environmentLit && light.distance < 1e29f) {
        light.valid = false;
    }
    const float muL = dot(outward, light.direction);
    if (light.valid && muL > 0.0f) {
        float misWeight = 1.0f;
        if (light.lightPdf > 0.0f && bouncesLeft) {
            misWeight = light.lightPdf / (light.lightPdf + muL * SLAB_INV_PI);
        }
        const float3 unoccluded = PATH_TRACE_EXIT_FACTOR(muL) * (muL * SLAB_INV_PI) * light.radiance / light.pdf * misWeight;
        if (any(unoccluded > 0.0f)) {
            payload.unoccluded = unoccluded;
            payload.shadowDirection = PathTracePackDirection(light.direction);
            payload.shadowTMax = light.distance;
        }
    }
    const float3 next = PathTraceCosineAround(outward, PathRngNext2(rng));
    const float muN = dot(outward, next);
    if (muN > 0.0f) {
        payload.hitT = t;
        payload.bsdfPdf = muN * SLAB_INV_PI;
        payload.weight = PATH_TRACE_EXIT_FACTOR(muN);
        payload.nextDirection = PathTracePackDirection(next);
        payload.coneWidth = coneWidth;
        payload.coneSpread += 1.0f;
    }
    else {
        payload.hitT = -1.0f;
    }
#undef PATH_TRACE_EXIT_FACTOR
    payload.rngState = rng.state;
    payload.rngIncrement = rng.increment;
}
#endif

#if !defined(PATH_TRACE_PROGRAM)
// The general radiance group's closest hit: a hit whose row has neither a program hit group nor the proxy's in the bound
// table (PathTraceProgramGroup returned 0). There is no fixed material shade (stage 14c), so the path ends here, as a
// program hit that does not resolve ends it. The pass holds its output until the proxy's group is in the table
// (PathTracePass.h), so this runs only for rows with no binding at all.
[shader("closesthit")]
void PathTraceUnboundClosestHit(inout PathTracePayload payload, BuiltInTriangleIntersectionAttributes attributes)
{
    payload.hitT = PATH_TRACE_HIT_UNRESOLVED;
    if (PathWatchEnabled()) {
        PathWatchRecord(CLOD_RT_WATCH_RESOLVE_FAILED, payload.bounce, 0u, DispatchRaysIndex().xy,
            uint4(InstanceID(), InstanceIndex(), ClusterID(), PrimitiveIndex()), 0u, 0u.xxx, uint3(0u, asuint(RayTCurrent()), 0u), 0u.xxx);
    }
}

// Instances whose materials neither alpha test nor blend nor transmit are forced opaque when the TLAS is built, so these run only
// for those. A blended hit (D166) is passed with the probability of its uncovered share (u, a number of the path's); its covered
// share is the closest hit's, which shades the surface and samples what it transmits (OP10.9).
bool PathTraceHitIsTransparent(BuiltInTriangleIntersectionAttributes attributes, float coneSpread, uint seed)
{
    if (PathTraceSkipAlphaTest(InstanceID())) return false;
    StructuredBuffer<CLodRtClasInfo> clasInfo = ResourceDescriptorHeap[CLOD_RT_SEC_CLAS_INFO_SRV];
    const CLodRtCandidateThrough through = CLodRtCandidateThroughOf(clasInfo, InstanceID(), InstanceIndex(), ClusterID(), PrimitiveIndex(),
        attributes.barycentrics, WorldRayDirection(), RayTCurrent(), coneSpread,
        (RayFlags() & RAY_FLAG_CULL_BACK_FACING_TRIANGLES) != 0u && HitKind() == HIT_KIND_TRIANGLE_BACK_FACE);
    const float u = through.translucent ? float(CLodRtHashUint(seed ^ CLodRtHashUint(PrimitiveIndex() ^ asuint(RayTCurrent()))) >> 8u) * (1.0f / 16777216.0f) : 0.0f;
    return CLodRtThroughPasses(through, u, true);
}

[shader("anyhit")]
void PathTraceRadianceAnyHit(inout PathTracePayload payload, BuiltInTriangleIntersectionAttributes attributes)
{
    g_clodPathHitIsPrimary = payload.bounce == 0u;
    if (PathTraceHitIsTransparent(attributes, payload.alphaConeSpread, payload.rngState ^ (payload.rngIncrement * 0x9E3779B9u))) {
        IgnoreHit();
    }
}

[shader("anyhit")]
void PathTraceShadowAnyHit(inout PathTraceShadowPayload payload, BuiltInTriangleIntersectionAttributes attributes)
{
    if (PathTraceHitIsTransparent(attributes, payload.alphaConeSpread, DispatchRaysIndex().x + DispatchRaysIndex().y * 65521u)) {
        IgnoreHit();
    }
}
#else // PATH_TRACE_PROGRAM

#if PATH_TRACE_WATCH
// The pixel watch's records of a program hit (pathTracingWatch.hlsli): a primary hit that ended with nothing to trace, a
// surface or a BSDF result out of range, and the hit at a picked pixel.
void PathTraceWatchProgramHit(PathTracePayload payload, PathBsdfContext context, PathTraceProgramHit hit, PathLightSample light, float t)
{
    const bool isPrimary = payload.bounce == 0u;
    const uint4 ids = uint4(InstanceID(), InstanceIndex(), ClusterID(), PrimitiveIndex());
    if (isPrimary && payload.shadowTMax <= 0.0f && payload.hitT < 0.0f) {
        // misc: 1 the light sample was valid, 2 no lobe has weight, 4 a lobe weight isn't finite, 8 the light's BSDF value
        // isn't finite, 16 the normal isn't finite, 32 the light's radiance or pdf isn't finite.
        const float3 lightValue = light.valid ? PathBsdfEval(context, light.direction) : 0.0f.xxx;
        const uint why = (light.valid ? 1u : 0u) | (all(context.lobeProbabilities == 0.0f) ? 2u : 0u)
            | (!all(isfinite(context.lobeProbabilities)) ? 4u : 0u) | (!PathWatchFinite3(lightValue) ? 8u : 0u)
            | (!PathWatchFinite3(context.normal) ? 16u : 0u) | (!all(isfinite(float4(light.radiance, light.pdf))) ? 32u : 0u);
        PathWatchRecord(CLOD_RT_WATCH_PRIMARY_ENDED, 0u, 0u, DispatchRaysIndex().xy, ids, why,
            asuint(float3(context.normDotView, context.specularAlpha, t)),
            asuint(float3(light.valid ? dot(context.normal, light.direction) : -2.0f, light.valid ? dot(context.geometricNormal, light.direction) : -2.0f,
                PathTraceLuminance(lightValue))),
            asuint(context.lobeProbabilities.xyz));
    }

    // The hit's surface values: the guide closure's (closure 0's albedo, the root emission).
    const float3 albedo = hit.tree.closures[0].diffuseAlbedo;
    const float3 emissive = context.emission;
    const float2 scalars = float2(context.guideRoughness, hit.tree.coverage);
    uint bad = 0u;
    if (!PathWatchFinite3(albedo)) bad |= CLOD_RT_WATCH_ALBEDO_NON_FINITE;
    else if (any(albedo > 1.001f) || any(albedo < 0.0f)) bad |= CLOD_RT_WATCH_ALBEDO_RANGE;
    if (!PathWatchFinite3(emissive)) bad |= CLOD_RT_WATCH_EMISSIVE_NON_FINITE;
    else if (PathTraceLuminance(emissive) > CLOD_RT_WATCH_EMISSIVE_LIMIT) bad |= CLOD_RT_WATCH_EMISSIVE_HUGE;
    if (!all(isfinite(scalars))) bad |= CLOD_RT_WATCH_SCALAR_NON_FINITE;
    if (!PathWatchFinite3(context.guideNormal) || dot(context.guideNormal, context.guideNormal) < 0.25f) bad |= CLOD_RT_WATCH_NORMAL_BAD;
    if (payload.hitT >= 0.0f) {
        if (!PathWatchFinite3(payload.weight)) bad |= CLOD_RT_WATCH_WEIGHT_NON_FINITE;
        else if (PathTraceLuminance(payload.weight) > CLOD_RT_WATCH_WEIGHT_LIMIT) bad |= CLOD_RT_WATCH_WEIGHT_HUGE;
    }
    if (payload.shadowTMax > 0.0f) {
        if (!PathWatchFinite3(payload.unoccluded)) bad |= CLOD_RT_WATCH_DIRECT_NON_FINITE;
        else if (PathTraceLuminance(payload.unoccluded) > asfloat(CLOD_RT_PT_WATCH_BRIGHT)) bad |= CLOD_RT_WATCH_DIRECT_HUGE;
    }
    if (bad != 0u) {
        PathWatchRecord(CLOD_RT_WATCH_BAD_MATERIAL, payload.bounce, bad, DispatchRaysIndex().xy, ids, hit.materialRow, asuint(albedo), asuint(emissive),
            asuint(float3(scalars.x, scalars.y, PathTraceLuminance(payload.hitT >= 0.0f ? payload.weight : payload.unoccluded))));
    }
    if (isPrimary && PathWatchIsPicked(DispatchRaysIndex().xy, DispatchRaysDimensions().xy)) {
        // How the hit found its material, in the fields CLodPixelPick reports for raster (CLOD_RT_WATCH_PICKED_HIT).
        const uint draw = CLodVisibleClusterInstanceID(g_clodRtPackedCluster);
        const uint transformIndex = g_clodRtHitTransformIndex;
        const uint meshlet = CLodVisibleClusterLocalMeshletIndex(g_clodRtPackedCluster);
        const ClodMeshTemplate meshTemplate = ClodLoadMeshTemplateForDraw(draw);
        const uint slab = CLodVisibleClusterPageSlabDescriptorIndex(g_clodRtPackedCluster);
        const uint pageOffset = CLodVisibleClusterPageSlabByteOffset(g_clodRtPackedCluster);
        const uint descriptorOffset = LoadPageHeader(slab, pageOffset).descriptorOffset;
        const uint descriptorWord = CLodLoadMeshletMaterialSlot(slab, pageOffset, descriptorOffset, meshlet);
        const CLodPartPageHeader part = CLodLoadPartPageHeader(slab, pageOffset);
        const uint partSlots = part.materialSlotCount > 1u ? 1u : 0u;
        const uint group = CLodLoadPageRun(slab, pageOffset, part.runsOffset, LoadMeshletDescriptor(slab, pageOffset, descriptorOffset, meshlet).run).group;
        PathWatchRecord(CLOD_RT_WATCH_PICKED_HIT, 0u, 0u, DispatchRaysIndex().xy, ids, hit.materialRow, uint3(draw, transformIndex, part.owner),
            uint3(meshlet | (group << CLOD_RT_WATCH_PICKED_GROUP_SHIFT), CLodAssemblyMaterialBase(transformIndex), descriptorWord | (partSlots << 31u)),
            uint3(hit.materialSlot, meshTemplate.materialSlotBase, meshTemplate.materialSlotCount));
        // Then the material data rows of the draw's first palette entries, for comparing with raster's record.
        uint palette[14];
        [unroll]
        for (uint k = 0u; k < 14u; ++k) {
            palette[k] = k < meshTemplate.materialSlotCount ? ClodHostMaterialDataIndex(meshTemplate.materialSlotBase + k) : 0xFFFFFFFFu;
        }
        PathWatchRecord(CLOD_RT_WATCH_PICKED_HIT, 0u, CLOD_RT_WATCH_PICKED_PALETTE, DispatchRaysIndex().xy,
            uint4(palette[0], palette[1], palette[2], palette[3]), palette[4], uint3(palette[5], palette[6], palette[7]),
            uint3(palette[8], palette[9], palette[10]), uint3(palette[11], palette[12], palette[13]));
    }
}
#endif // PATH_TRACE_WATCH

// A material program's closest hit (OP5 stage 9): its fitted kernel at the hit (pathTracingProgram.hlsli), shaded as a fixed
// material's form is. The hit group is selected only for rows bound to the program, or for the proxy's fallback, so a sample
// that does not resolve ends the path, as a fixed hit that does not resolve does.
[shader("closesthit")]
void PATH_TRACE_PROGRAM_EXPORT(inout PathTracePayload payload, BuiltInTriangleIntersectionAttributes attributes)
{
    const float t = RayTCurrent();
    const float3 rayDirection = WorldRayDirection();
    const float3 position = WorldRayOrigin() + rayDirection * t;
    const float coneWidth = payload.coneWidth + payload.coneSpread * t;

    PathTraceProgramHit hit;
    if (!PathTraceEvaluateProgram(InstanceID(), InstanceIndex(), ClusterID(), PrimitiveIndex(), attributes.barycentrics,
            HitKind() == HIT_KIND_TRIANGLE_FRONT_FACE, position, rayDirection, coneWidth, payload.bounce == 0u, hit)) {
        payload.hitT = PATH_TRACE_HIT_UNRESOLVED;
        if (PathWatchEnabled()) {
            StructuredBuffer<CLodRtClasInfo> clasInfo = ResourceDescriptorHeap[CLOD_RT_SEC_CLAS_INFO_SRV];
            const CLodRtClasInfo info = clasInfo[ClusterID()];
            PathWatchRecord(CLOD_RT_WATCH_RESOLVE_FAILED, payload.bounce, 0u, DispatchRaysIndex().xy,
                uint4(InstanceID(), InstanceIndex(), ClusterID(), PrimitiveIndex()), hit.materialRow,
                uint3(CLodPageDescriptorIndex(info.pageAddress), CLodPageByteOffset(info.pageAddress) >> CLOD_PAGE_ADDRESS_OFFSET_SHIFT, info.localMeshlet), uint3(info.flags, asuint(t), 0u), asuint(position));
        }
        return;
    }
#if !SLAB_SURFACE_TRANSMISSION && PATH_TRACE_PAYLOAD_INTERIOR
    // A lean hit (PATH_TRACE_PROGRAM_TRANSMITS 0) as a random walk's exit: a surface inside another's medium that does not transmit
    // ends the walk's path (D136; W251).
    if ((payload.interiorEvent & PATH_TRACE_INTERIOR_WALK) != 0u) {
        payload.hitT = -1.0f;
        return;
    }
#endif
#if SLAB_SURFACE_TRANSMISSION
    // Specular transmission (OP10.9): a back face is seen from inside the object (single-sided walls close their meshes, D144), where a
    // thick closure is the bare interface at 1 / ior; the path's wavelength sets the IOR of a dispersive one. The object's other side
    // is the medium the ray comes through at a front face, the one around the object at a back face.
    g_SlabTransmissionInside = HitKind() != HIT_KIND_TRIANGLE_FRONT_FACE;
    g_SlabTransmissionOuterIor = (payload.interiorEvent & PATH_TRACE_INTERIOR_WALK) != 0u ? 1.0f
        : asfloat(g_SlabTransmissionInside ? payload.medium.y : payload.medium.x);
    g_SlabTransmissionWavelength = payload.wavelength;
#endif
    PathBsdfContext context = PathBsdfMakeContextFromTree(hit.tree, hit.geometricNormalWS, -rayDirection);
#if SLAB_SURFACE_TRANSMISSION
    // Dispersion (OP10.9; Wilkie et al. 2014's hero wavelength with the secondaries dropped at the first dispersive surface, which in
    // an RGB path is one wavelength drawn there): the first dispersive surface draws the path's wavelength, and its spectral weight
    // over the pdf (mean white) scales everything after it. Materials without dispersion never draw one.
    float3 spectralWeight = 1.0f.xxx;
#if defined(SLAB_EXTENSION_KIND_INTERIOR) && MATERIALS_REGISTERED_EXTENSIONS
    [branch]
    if (payload.wavelength == 0.0f && PathTraceDispersion(context.lit) > 0.0f) {
        PathRng spectralRng;
        spectralRng.state = payload.rngState;
        spectralRng.increment = payload.rngIncrement;
        payload.wavelength = LensSampleWavelength(PathRngNext1(spectralRng), spectralWeight);
        payload.rngState = spectralRng.state;
        g_SlabTransmissionWavelength = payload.wavelength;
    }
#endif
#endif
#if SLAB_SURFACE_TRANSMISSION
    // The subsurface random walk (OP10.6): a segment from inside ends here, at the medium's exit; a hit from outside on a closure
    // with a SUBSURFACE extension enters the medium through its diffuse transmission instead of reflecting the fallback's share.
    uint subsurfaceClosure = 0u;
    uint4 subsurfaceWords = 0u.xxxx;
    float subsurfaceWeight = 0.0f;
    bool subsurface = false;
#if PATH_TRACE_SUBSURFACE
    subsurface = (CLOD_RT_PT_FLAGS & PATH_TRACE_FLAG_SUBSURFACE_FALLBACK) == 0u
        && PathTraceFindSubsurface(context.lit, subsurfaceClosure, subsurfaceWords, subsurfaceWeight);
#endif
    if ((payload.interiorEvent & PATH_TRACE_INTERIOR_WALK) != 0u) {
        PathTraceShadeWalkExit(payload, context, subsurface, subsurfaceClosure, position, t, rayDirection, hit.geometricNormalWS, coneWidth);
        return;
    }
    const bool walkEntry = subsurface && HitKind() == HIT_KIND_TRIANGLE_FRONT_FACE;
#if PATH_TRACE_SUBSURFACE
    if (walkEntry) {
        PathTraceSubsurfaceFold(context, subsurfaceClosure, subsurfaceWords, subsurfaceWeight);
    }
#endif
#endif
    // A single-sided material's wall closes its mesh (PATH_TRACE_INTERIOR_THIN): crossing it at a front face enters, at a back face
    // leaves. By the hit's face: a back face's geometric normal is turned to the ray.
    const MaterialCoverageInfo coverage = ClodHostLoadCoverage(ClodHostRasterMaterial(hit.materialSlot));
    const bool closedWall = (coverage.rasterFlags & CLOD_RASTER_FLAG_DOUBLE_SIDED) == 0u;
    const uint closedWallEvent = !closedWall ? 0u : (HitKind() == HIT_KIND_TRIANGLE_FRONT_FACE ? PATH_TRACE_INTERIOR_ENTER : PATH_TRACE_INTERIOR_EXIT);
    const PathLightSample light = PathTraceShadeForm(payload, context, position, t, rayDirection, hit.geometricNormalWS, hit.motionVector, coneWidth,
        context.guideRoughness * context.guideRoughness, closedWallEvent, coverage.rayTransmission.w != 2.0f);
#if SLAB_SURFACE_TRANSMISSION
    payload.weight *= spectralWeight;
    payload.unoccluded *= spectralWeight;
#if defined(SLAB_EXTENSION_KIND_INTERIOR) && MATERIALS_REGISTERED_EXTENSIONS
    // Into a thick object with a volume (OP10.9), or out of it: ray generation absorbs along the segments inside.
    uint4 volumeWords;
    [branch]
    if ((payload.interiorEvent & (PATH_TRACE_INTERIOR_ENTER | PATH_TRACE_INTERIOR_EXIT)) != 0u && PathTraceFindVolume(context.lit, volumeWords)) {
        payload.interiorEvent |= PATH_TRACE_INTERIOR_ABSORB;
        payload.medium = volumeWords;
    }
#endif
#endif
#if SLAB_SURFACE_TRANSMISSION
    if (walkEntry) {
        // Light behind the entry point reaches it through the medium, by the walk: no thin crossing for the light sample.
        if ((payload.interiorEvent & PATH_TRACE_INTERIOR_SHADOW_THROUGH) != 0u) {
            payload.shadowTMax = 0.0f;
            payload.unoccluded = 0.0f.xxx;
        }
        const uint crossing = PATH_TRACE_INTERIOR_ENTER | PATH_TRACE_INTERIOR_EXIT | PATH_TRACE_INTERIOR_THIN;
#if PATH_TRACE_SHEETS
        if (!g_pathTraceWentStraight)
#endif
        payload.interiorEvent = (payload.interiorEvent & crossing) != 0u ? PATH_TRACE_INTERIOR_SUBSURFACE : 0u;
        payload.medium = subsurfaceWords;
        // The walk starts just under the surface: the 2 cm of an ordinary crossing would skip a millimetre medium's near-surface
        // light. A segment from here moves away from the entry face, so it cannot hit it.
        const float3 inward = dot(hit.geometricNormalWS, rayDirection) <= 0.0f ? -hit.geometricNormalWS : hit.geometricNormalWS;
        const float magnitude = max(abs(position.x), max(abs(position.y), abs(position.z)));
        payload.throughOrigin = position + inward * max(1.0e-4f, magnitude * 3e-7f);
    }
#endif
#if PATH_TRACE_WATCH
    // Only with the watch on (PathTraceWatchRequested): it evaluates the BSDF once more, about an eighth of the hit's DXC work
    // even where PathWatchEnabled() folds to false.
    if (PathWatchEnabled()) {
        PathTraceWatchProgramHit(payload, context, hit, light, t);
    }
#endif
#if defined(PATH_TRACE_PROGRAM_TINT)
    // BR_PT_PROGRAM_TINT=1 (PathTracePrograms.cpp): primary hits glow green, or magenta through the proxy, to show the hit group ran.
    if (payload.bounce == 0u)
    {
#if defined(PATH_TRACE_PROGRAM_PROXY)
        payload.emitted += float3(4.0f, 0.0f, 4.0f);
#else
        payload.emitted += float3(0.0f, 4.0f, 0.0f);
#endif
    }
#endif
}

#endif // PATH_TRACE_PROGRAM
