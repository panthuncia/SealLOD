#ifndef MATERIALS_MATERIAL_KERNEL_HLSLI
#define MATERIALS_MATERIAL_KERNEL_HLSLI

// The material kernel (Materials_Overhaul_Plan.md §5.1; docs/material/Materials_Codegen.md §6; Materials_Surface_Gpu.md §7): one
// program's evaluation for one sample, as a consumer (a bin's pixel kernel, a hit shader) runs it:
//
//   fetch      MaterialsHostFetch(input, row, kRequirementsSurface): what the program's surface slice reads, nothing else
//   feedback   one footprint per coordinate base (materialFootprint.hlsli), where the host asks for it
//   values     the generated EvaluateSurface: values, closures, weights, C and U in registers
//   form       the pending Parameter-mode merges, then the surface as one tree (MaterialsForm; surfaceForm.hlsli)
//   compose    run-time composition with the instance's overlay source (plan §7.1): MATERIALS_KERNEL_COMPOSE
//   emission   N8's fold at the view direction
//   fit        the preset's plan (SlabFit.h ApplyFitPlan), or the overlay plan for a composed form: MATERIALS_KERNEL_FIT
//
// The includer includes materialProgram.hlsli, its host file and the program's generated file, then defines
// MATERIAL_PROGRAM as the program's namespace (mp_<key>) before including this. MaterialsEvaluateKernel (the generated
// surface as is) is always there; MaterialsEvaluateFittedKernel needs MATERIALS_KERNEL_FIT=1.
//
// The form's capacity comes from the program's file (mp_<key>_FORM_CLOSURES, _FORM_SINKS, _OVERLAY_SINKS) unless the includer
// defines MATERIALS_FORM_MAX_CLOSURES and MATERIALS_FORM_MAX_SINKS itself (a shader that holds several programs). With
// MATERIALS_KERNEL_COMPOSE the host defines MATERIALS_KERNEL_OVERLAY_MAX_CLOSURES (its sources' most closures, default 1) and
//
//   bool MaterialsHostOverlaySource(MaterialsHostKernelInput input, MaterialsInstanceRow row, out MaterialsKernelOverlay o)
//
// which returns false when the instance has no overlay. A host with registered overlay sources (Materials/OverlaySources.h)
// defines MATERIALS_OVERLAY_DISPATCH instead, and materialOverlay.hlsli implements it from the instance's overlay record. A glint closure needs a host with MATERIALS_PROGRAM_GLINTS
// (materialProgram.hlsli): the kernel encodes the storage words of its glint context (SlabEncodeGlint) from the closure's glint
// inputs at its glint coordinate (MATERIALS_CLOSURE_GLINT_COORD), or at the host's MaterialsHostDefaultGlintUv when it has none.
// Without it the kernel drops the variant (the smooth lobe, as the fit's DropVariant).
//
// A registered closure kind's record inputs are encoded here, after the pending merges, by the kind's GPU EncodeRecord
// (SlabExtensionEncodeRecord, MaterialsKinds/slabRegisteredKinds.hlsli): from the form on, MaterialsClosure.record holds the
// record, as the fixed path's slab row does.

#ifndef MATERIAL_PROGRAM
#error "materialKernel.hlsli: define MATERIAL_PROGRAM as the generated program's namespace"
#endif
#ifndef MATERIALS_KERNEL_COMPOSE
#define MATERIALS_KERNEL_COMPOSE 0
#endif
#ifndef MATERIALS_KERNEL_FIT
#define MATERIALS_KERNEL_FIT 0
#endif
#if MATERIALS_KERNEL_COMPOSE && !MATERIALS_KERNEL_FIT
#error "MATERIALS_KERNEL_COMPOSE needs MATERIALS_KERNEL_FIT: the composed form is fitted with the overlay plan"
#endif

#if defined(MATERIALS_PROGRAM_GLINTS)
#include "MaterialsShaders/include/slabGlint.hlsli"

// A glint closure's storage words: its parameters (density, micro roughness, filter width) at its lattice coordinate's
// footprint. The program's coordinate (glint_texcoord) is in MaterialX space and the lattice in D3D texture space: v flips.
uint4 MaterialsKernelGlintWords(MaterialsHostKernelInput input, MaterialsClosure c)
{
    float2 uv;
    float2 dUVdx;
    float2 dUVdy;
    if ((c.flags & (MATERIALS_CLOSURE_GLINT_COORD | MATERIALS_CLOSURE_GLINT_COORD_TEXTURE)) ==
        (MATERIALS_CLOSURE_GLINT_COORD | MATERIALS_CLOSURE_GLINT_COORD_TEXTURE))
    {
        uv = c.glintUv;
        dUVdx = c.glintGrad.xy;
        dUVdy = c.glintGrad.zw;
    }
    else if ((c.flags & MATERIALS_CLOSURE_GLINT_COORD) != 0u)
    {
        uv = float2(c.glintUv.x, 1.0f - c.glintUv.y);
        dUVdx = float2(c.glintGrad.x, -c.glintGrad.y);
        dUVdy = float2(c.glintGrad.z, -c.glintGrad.w);
    }
    else
    {
        MaterialsHostDefaultGlintUv(input, uv, dUVdx, dUVdy);
    }
    return SlabEncodeGlint(SlabGlintPrepare(SlabUnpackGlintParameters(c.glint), uv, dUVdx, dUVdy));
}
#endif

#if defined(MATERIALS_PROGRAM_FOOTPRINTS)
// The footprint write (materialFootprint.hlsli). Keeps the finest of the wave's values per word (a wave may hold several instance rows: one word per pass of the loop).
void MaterialsRecordFootprint(uint buffer, uint word, float footprintLog2)
{
    RWStructuredBuffer<uint> footprints = ResourceDescriptorHeap[NonUniformResourceIndex(buffer)];
    const uint value = MaterialsEncodeFootprint(footprintLog2);
    if (WaveActiveAllEqual(word) && WaveActiveAllEqual(buffer))
    {
        const uint waveValue = WaveActiveMin(value);
        if (WaveIsFirstLane())
        {
            uint previous;
            InterlockedMin(footprints[word], waveValue, previous);
        }
        return;
    }
    // Mixed words: one word per iteration, the reduction masking the other words' lanes itself (lanes need not reconverge
    // inside a loop with divergent exits).
    for (;;)
    {
        const uint leader = WaveReadLaneFirst(word);
        const uint groupValue = WaveActiveMin(word == leader ? value : 0xFFFFFFFFu);
        if (word == leader)
        {
            if (WaveIsFirstLane())
            {
                uint previous;
                InterlockedMin(footprints[leader], groupValue, previous);
            }
            return;
        }
    }
}

#endif

// Footprint feedback (materialFootprint.hlsli): one report per coordinate base of the program into
// Materials::Programs::Footprints at the sample's instance row, for a host that defines MATERIALS_PROGRAM_FOOTPRINTS. Coverage
// evaluations report nothing.
void MaterialsKernelReportFootprints(MaterialsHostKernelInput input, MaterialsInstanceRow row, MaterialsHostSample s)
{
#if defined(MATERIALS_PROGRAM_FOOTPRINTS)
    if (MATERIAL_PROGRAM::kFeedbackBaseCount == 0u)
    {
        return;
    }
    const uint buffer = ResourceDescriptorIndex(Materials::Programs::Footprints);
    uint instanceRow;
    uint program;
    uint2 stableSceneId;
    MaterialsHostStableSceneId(s, instanceRow, program, stableSceneId);
    [unroll]
    for (uint b = 0; b < MATERIAL_PROGRAM::kFeedbackBaseCount; ++b)
    {
        const float footprint = MATERIAL_PROGRAM::FeedbackFootprint(s, row, b);
        if (footprint < MATERIALS_FOOTPRINT_NONE)
        {
            MaterialsRecordFootprint(buffer, instanceRow * MATERIALS_FOOTPRINT_BASES + b, footprint);
        }
    }
#endif
}

MATERIAL_PROGRAM::Surface MaterialsEvaluateKernel(MaterialsHostKernelInput input, MaterialsInstanceRow row)
{
    const MaterialsHostSample s = MaterialsHostFetch(input, row, MATERIAL_PROGRAM::kRequirementsSurface);
    MaterialsKernelReportFootprints(input, row, s);
    return MATERIAL_PROGRAM::EvaluateSurface(s, row);
}

// The coverage-only kernel (depth, shadow and visibility passes): the coverage slice and its cutoff.
bool MaterialsEvaluateCoverageKernel(MaterialsHostKernelInput input, MaterialsInstanceRow row)
{
    if (MATERIAL_PROGRAM::kAlphaMode != 1u)
    {
        return true; // opaque and blended programs pass the visibility test; blending weighs coverage elsewhere
    }
    const MaterialsHostSample s = MaterialsHostFetch(input, row, MATERIAL_PROGRAM::kRequirementsCoverage);
    return MATERIAL_PROGRAM::EvaluateCoverage(s, row) >= MATERIAL_PROGRAM::EvaluateAlphaCutoff(s, row);
}

// The throughput-only kernel (passes that need only how much light a surface lets through: AVBOIT's occupancy and capture;
// Materials_Cutover.md A3): the surface slice's root coverage C and occupied transmittance U, as float4(U, C), without the form,
// the fit, the emission fold or footprint feedback. They are the fitted tree's C and U: the fit and the fold keep them. A
// composed form (MATERIALS_KERNEL_COMPOSE) changes them, so a composing host has no such kernel: it runs
// MaterialsEvaluateFittedKernel.
#if !MATERIALS_KERNEL_COMPOSE
float4 MaterialsEvaluateThroughputKernel(MaterialsHostKernelInput input, MaterialsInstanceRow row)
{
    const MaterialsHostSample s = MaterialsHostFetch(input, row, MATERIAL_PROGRAM::kRequirementsSurface);
    const MATERIAL_PROGRAM::Surface surface = MATERIAL_PROGRAM::EvaluateSurface(s, row);
    return float4(surface.occupied, surface.coverage);
}
#endif

#if MATERIALS_KERNEL_FIT

#define MATERIALS_KERNEL_CAT2(a, b) a##b
#define MATERIALS_KERNEL_CAT(a, b) MATERIALS_KERNEL_CAT2(a, b)
#define MATERIALS_KERNEL_PROGRAM_CLOSURES MATERIALS_KERNEL_CAT(MATERIAL_PROGRAM, _FORM_CLOSURES)
#define MATERIALS_KERNEL_PROGRAM_SINKS MATERIALS_KERNEL_CAT(MATERIAL_PROGRAM, _FORM_SINKS)
#define MATERIALS_KERNEL_PROGRAM_OVERLAY_SINKS MATERIALS_KERNEL_CAT(MATERIAL_PROGRAM, _OVERLAY_SINKS)

#if MATERIALS_KERNEL_COMPOSE
#ifndef MATERIALS_KERNEL_OVERLAY_MAX_CLOSURES
#define MATERIALS_KERNEL_OVERLAY_MAX_CLOSURES 1
#endif
#ifndef MATERIALS_FORM_MAX_CLOSURES
#define MATERIALS_FORM_MAX_CLOSURES (MATERIALS_KERNEL_PROGRAM_CLOSURES + MATERIALS_KERNEL_OVERLAY_MAX_CLOSURES)
#endif
#ifndef MATERIALS_FORM_MAX_SINKS
#if MATERIALS_KERNEL_PROGRAM_OVERLAY_SINKS > MATERIALS_KERNEL_PROGRAM_SINKS
#define MATERIALS_FORM_MAX_SINKS MATERIALS_KERNEL_PROGRAM_OVERLAY_SINKS
#else
#define MATERIALS_FORM_MAX_SINKS MATERIALS_KERNEL_PROGRAM_SINKS
#endif
#endif
#else
#ifndef MATERIALS_FORM_MAX_CLOSURES
#define MATERIALS_FORM_MAX_CLOSURES MATERIALS_KERNEL_PROGRAM_CLOSURES
#endif
#ifndef MATERIALS_FORM_MAX_SINKS
#define MATERIALS_FORM_MAX_SINKS MATERIALS_KERNEL_PROGRAM_SINKS
#endif
#endif

#include "MaterialsShaders/include/surfaceForm.hlsli"
#include "MaterialsShaders/include/surfaceFit.hlsli"
#include "MaterialsShaders/include/surfaceCompose.hlsli"
#include "MaterialsShaders/include/surfaceLighting.hlsli"

// The generated surface as a form: the pending merges done, closure i as node i, split s as node kClosureCount + s (the node
// ids of the program's plans).
MaterialsForm MaterialsKernelForm(MaterialsHostKernelInput input, MATERIAL_PROGRAM::Surface surface)
{
    [unroll]
    for (uint m = 0; m < MATERIAL_PROGRAM::kMergeCount; ++m)
    {
        MaterialsFitPendingMerge(surface.closures[MATERIAL_PROGRAM::kMergeTargets[m]], surface.mergeSources[m], surface.mergeWeights[m]);
    }
    MaterialsForm f = MaterialsFormEmpty();
    const uint closures = MATERIAL_PROGRAM::kClosureCount;
    const uint splits = MATERIAL_PROGRAM::kSplitCount;
    f.closureCount = closures;
    f.nodeCount = closures + splits;
    f.coverage = surface.coverage;
    f.occupied = surface.occupied;
    f.occlusion = surface.occlusion;
    f.root = closures == 0u ? MATERIALS_FORM_NONE : (splits == 0u ? 0 : (int)(closures + (MATERIAL_PROGRAM::kClosurePaths[0] >> 1)));
    [unroll]
    for (uint i = 0; i < closures; ++i)
    {
        MaterialsClosure c = surface.closures[i];
        f.weight[i] = c.weight;
        f.alive[i] = true;
        // A registered kind's record: the generated surface holds its record inputs (merged in parameter mode, as the reference
        // lerps them before encoding); the kind's EncodeRecord makes the record storage and lighting read (FromBase).
        if (MaterialsKindIsRegisteredClosure(c.kind))
        {
            c.record = asfloat(SlabExtensionEncodeRecord(c.kind, c.record, MATERIAL_PROGRAM::kClosureRecordComponents[i]));
        }
        if ((c.flags & MATERIALS_CLOSURE_GLINT) != 0u)
        {
#if defined(MATERIALS_PROGRAM_GLINTS)
            f.glintWords[i] = MaterialsKernelGlintWords(input, c);
            f.glintStrength[i] = 1.0f;
#else
            c.flags &= ~MATERIALS_CLOSURE_GLINT;
#endif
        }
        f.closures[i] = c;
    }
    [unroll]
    for (uint s = 0; s < splits; ++s)
    {
        f.kind[closures + s] = (int)MATERIAL_PROGRAM::kSplitKinds[s];
        f.weight[closures + s] = surface.splitWeights[s];
        f.alive[closures + s] = true;
    }
    const uint stride = max(MATERIAL_PROGRAM::kMaxPath, 1u);
    [unroll]
    for (uint i = 0; i < closures; ++i)
    {
        const uint length = MATERIAL_PROGRAM::kClosurePathLength[i];
        [unroll]
        for (uint k = 0; k < MATERIAL_PROGRAM::kMaxPath; ++k)
        {
            if (k < length)
            {
                const uint step = MATERIAL_PROGRAM::kClosurePaths[i * stride + k];
                const int child = k + 1u < length ? (int)(closures + (MATERIAL_PROGRAM::kClosurePaths[i * stride + k + 1u] >> 1)) : (int)i;
                MaterialsFormLink(f, (int)(closures + (step >> 1)), step & 1u, child);
            }
        }
    }
    return f;
}

#if MATERIALS_KERNEL_COMPOSE
// The instance's overlay (the host's): a fresh source form, the operator, its weight (MixOver w, LayerOver c), the LayerOver
// thickness, and the source's id (FNV-1a 32 of its name, as kOverlaySources holds it).
struct MaterialsKernelOverlay
{
    MaterialsForm source;
    uint op;
    float weight;
    float thickness;
    uint sourceId;
};

// The host's (see the top of this file); defined after this file.
bool MaterialsHostOverlaySource(MaterialsHostKernelInput input, MaterialsInstanceRow row, out MaterialsKernelOverlay o);

// The overlay plan for (source, operator, preset), or ~0u when the program has none.
uint MaterialsKernelOverlayPlan(uint sourceId, uint op, uint preset)
{
    [loop]
    for (uint p = 0; p < MATERIAL_PROGRAM::kOverlayPlanCount; ++p)
    {
        if (MATERIAL_PROGRAM::kOverlaySources[p] == sourceId && MATERIAL_PROGRAM::kOverlayOperators[p] == op && MATERIAL_PROGRAM::kOverlayPresets[p] == preset)
        {
            return p;
        }
    }
    return ~0u;
}
#endif

// The fitted form for one sample: preset indexes the program's presets (MATERIAL_PROGRAM::kFitPresetCount: SurfaceLite). v is
// the view direction (world, unit, towards the viewer) for N8's emission fold. A program that is not fitted has no plans: its
// form is returned as generated (the record encoder then keeps its first four closures).
MaterialsForm MaterialsEvaluateFittedKernel(MaterialsHostKernelInput input, MaterialsInstanceRow row, float3 v, uint preset)
{
    MaterialsForm f = MaterialsKernelForm(input, MaterialsEvaluateKernel(input, row));
    uint first = 0u;
    uint last = 0u;
    bool overlayOps = false;
    if (preset < MATERIAL_PROGRAM::kFitPlanCount)
    {
        first = MATERIAL_PROGRAM::kFitPlanStart[preset];
        last = MATERIAL_PROGRAM::kFitPlanStart[preset + 1u];
    }
#if MATERIALS_KERNEL_COMPOSE
    MaterialsKernelOverlay o;
    if (MaterialsHostOverlaySource(input, row, o))
    {
        // N10, N11: the endpoints leave one side whole. A source the program has no plan for is not composed: storage holds
        // at most four closures, and only a plan made for the composed shape guarantees that.
        const uint endpoint = MaterialsComposeEndpoint(o.op, o.weight, f, o.source);
        const uint plan = MaterialsKernelOverlayPlan(o.sourceId, o.op, preset);
        if (endpoint == MATERIALS_COMPOSE_SOURCE)
        {
            f = o.source;
            f.overlay = true;
            first = 0u;
            last = 0u;
        }
        else if (endpoint == MATERIALS_COMPOSE_BOTH && plan != ~0u)
        {
            f = MaterialsComposeOverlay(f, o.source, o.op, o.weight, o.thickness);
            first = MATERIAL_PROGRAM::kOverlayPlanStart[plan];
            last = MATERIAL_PROGRAM::kOverlayPlanStart[plan + 1u];
            overlayOps = true;
        }
    }
#endif
    MaterialsFormFoldEmission(f, v);
    // One call site for every plan: MaterialsFitApplyOp is large, and inlining it per branch multiplies the kernel.
    [loop]
    for (uint k = first; k < last; ++k)
    {
#if MATERIALS_KERNEL_COMPOSE
        const uint op = overlayOps ? MATERIAL_PROGRAM::kOverlayOps[k] : MATERIAL_PROGRAM::kFitOps[k];
#else
        const uint op = MATERIAL_PROGRAM::kFitOps[k];
#endif
        MaterialsFitApplyOp(f, op);
    }
    return f;
}

#if MATERIALS_KERNEL_COMPOSE && defined(MATERIALS_OVERLAY_DISPATCH)
// The host's registered overlay sources (OP7.1): materialOverlay.hlsli implements MaterialsHostOverlaySource.
#include "MaterialsShaders/include/materialOverlay.hlsli"
#endif

#endif // MATERIALS_KERNEL_FIT

#endif // MATERIALS_MATERIAL_KERNEL_HLSLI
