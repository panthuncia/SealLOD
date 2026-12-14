// The screen overlay's accumulation (Materials_Overhaul_Plan.md §7, OP7.5; MaterialEvaluation.h Stage::Overlay): program
// evaluations accumulated into a per-pixel overlay, which the Compose stage composes over the stored surface at primary visibility
// (materialOverlayCompose.hlsl; include/overlayLayers.hlsli has the target's layout). The stage clears the target (ClearOverlayCS), then runs one step per
// layer in the host's order, each this shader compiled with the host's defines for the layer's program (OverlayPipelineDesc): a
// program bin's (ProgramBinDefines), with the host's layer resolve.
//
// A layer is a program instance over a box (decals are one use): each pixel whose visible surface lies in the box evaluates the
// program's fitted kernel at the SurfaceLite preset, with the host's layer sample (its UV sets are the box projection's, below),
// and adds its guide closure as a slab, with coverage = the program's coverage times the layer's weight, over what the earlier
// layers left ("over": d + a (1 - d); the parameters mix by d / that, so the first layer at a pixel is copied exactly). The
// pixel's operator and LayerOver thickness are the last layer's.
//
// The box: p = M (x, 1), M the layer's world-to-layer rows (materialOverlayRootConstants.h); inside when |p| <= 0.5 on every axis.
// Its UV (D3D texture space) is (p.x + 0.5, 0.5 - p.y), with screen gradients from the position's.
//
// The host implements, beside the program interface (MaterialsHost/materials_program_host.hlsli, materialProgram.hlsli):
//   MaterialsHost/materials_overlay_layer.hlsli
//     bool MaterialsHostResolveLayerPixel(uint2 pixel, uint instanceRow, out MaterialsHostKernelInput input,
//         out MaterialsInstanceRow row, out MaterialsOverlayQuery q)
//                                           the pixel's surface (false: none, or one the host does not overlay), as the
//                                           layer's program sees it: its kernel input and instance row, and its world position,
//                                           gradients and view-facing normal
//     void MaterialsHostSetLayerUv(float2 uv, float2 dUVdx, float2 dUVdy)
//                                           every UV set of the samples evaluated next reads this (D3D texture space)

// ClearOverlayCS is compiled without a program (the stage's own pipeline); AccumulateOverlayCS with one.

#include "ORGModuleServices/Modules/orgModuleAbi.hlsli"
#include "MaterialsShaders/include/materialOverlayRootConstants.h"

#define MATERIALS_OVERLAY_GROUP 8

[shader("compute")]
[numthreads(MATERIALS_OVERLAY_GROUP, MATERIALS_OVERLAY_GROUP, 1)]
void ClearOverlayCS(uint3 id : SV_DispatchThreadID)
{
    RWTexture2D<uint4> target = ResourceDescriptorHeap[MATERIALS_OVERLAY_TARGET];
    uint width, height;
    target.GetDimensions(width, height);
    if (id.x * 2u >= width || id.y * 2u >= height)
    {
        return;
    }
    target[id.xy * 2u] = 0u; // coverage 0: no overlay; the other texels are read only under coverage
}

#if defined(MATERIALS_EVALUATE_PROGRAM) && MATERIALS_EVALUATE_PROGRAM
#ifndef MATERIAL_PROGRAM_FILE
#error "materialOverlayAccumulate.hlsl: define MATERIAL_PROGRAM_FILE as the generated program's include path"
#endif
#ifndef MATERIALS_KERNEL_FIT
#define MATERIALS_KERNEL_FIT 1
#endif

#include "MaterialsShaders/include/surfaceTargets.hlsli"
#include "MaterialsShaders/include/slabTableLoads.hlsli"
#include "MaterialsShaders/include/materialProgram.hlsli"
#include MATERIAL_PROGRAM_FILE
#include "MaterialsShaders/include/materialKernel.hlsli"
#include "MaterialsHost/materials_overlay_layer.hlsli"

uint2 MaterialsOverlayExtent()
{
    RWTexture2D<uint4> target = ResourceDescriptorHeap[MATERIALS_OVERLAY_TARGET];
    uint width, height;
    target.GetDimensions(width, height);
    return uint2(width, height) / 2u;
}

[shader("compute")]
[numthreads(MATERIALS_OVERLAY_GROUP, MATERIALS_OVERLAY_GROUP, 1)]
void AccumulateOverlayCS(uint3 id : SV_DispatchThreadID)
{
    const uint2 pixel = id.xy;
    const uint2 extent = MaterialsOverlayExtent();
    if (pixel.x >= extent.x || pixel.y >= extent.y)
    {
        return;
    }
    MaterialsHostKernelInput input;
    MaterialsInstanceRow row;
    MaterialsOverlayQuery q;
    if (!MaterialsHostResolveLayerPixel(pixel, MATERIALS_OVERLAY_LAYER_ROW, input, row, q))
    {
        return;
    }
    const float3x4 m = float3x4(
        asfloat(MATERIALS_OVERLAY_LAYER_M00), asfloat(MATERIALS_OVERLAY_LAYER_M01), asfloat(MATERIALS_OVERLAY_LAYER_M02), asfloat(MATERIALS_OVERLAY_LAYER_M03),
        asfloat(MATERIALS_OVERLAY_LAYER_M10), asfloat(MATERIALS_OVERLAY_LAYER_M11), asfloat(MATERIALS_OVERLAY_LAYER_M12), asfloat(MATERIALS_OVERLAY_LAYER_M13),
        asfloat(MATERIALS_OVERLAY_LAYER_M20), asfloat(MATERIALS_OVERLAY_LAYER_M21), asfloat(MATERIALS_OVERLAY_LAYER_M22), asfloat(MATERIALS_OVERLAY_LAYER_M23));
    const float3 p = mul(m, float4(q.positionWS, 1.0f));
    if (any(abs(p) > 0.5f))
    {
        return;
    }
    const float3 px = mul((float3x3)m, q.dpdxWS);
    const float3 py = mul((float3x3)m, q.dpdyWS);
    MaterialsHostSetLayerUv(float2(p.x + 0.5f, 0.5f - p.y), float2(px.x, -px.y), float2(py.x, -py.y));

    const MaterialsForm form = MaterialsEvaluateFittedKernel(input, row, MaterialsHostSurfaceView(pixel), MATERIAL_PROGRAM::kFitPresetCount);
    const MaterialsTree tree = MaterialsTreeFromForm(form);
    if (tree.count == 0u)
    {
        return;
    }
    const float d = saturate(tree.coverage) * saturate(asfloat(MATERIALS_OVERLAY_LAYER_WEIGHT));
    if (!(d > 0.0f))
    {
        return;
    }
    // The guide closure, as a slab (the target holds one).
    const int guide = max(MaterialsTreeGuideClosure(tree), 0);
    MaterialsClosure c = tree.closures[0];
    [unroll]
    for (uint i = 1; i < MATERIALS_TREE_CLOSURES; ++i)
    {
        if ((int)i == guide)
        {
            c = tree.closures[i];
        }
    }

    RWTexture2D<uint4> target = ResourceDescriptorHeap[MATERIALS_OVERLAY_TARGET];
    const uint2 b = pixel * 2u;
    const uint4 t00 = target[b];
    const float a = saturate(asfloat(t00.w));
    const float coverage = d + a * (1.0f - d);
    const float k = d / coverage; // 1 where nothing is under the layer: the layer's values exactly
    float3 normal = c.normal;
    float3 albedo = c.diffuseAlbedo;
    float roughness = c.roughness;
    float3 f0 = c.f0;
    float diffuseRoughness = c.diffuseRoughness;
    float3 f90 = c.f90;
    if (k < 1.0f)
    {
        const uint4 t10 = target[b + uint2(1u, 0u)];
        const uint4 t01 = target[b + uint2(0u, 1u)];
        const uint4 t11 = target[b + uint2(1u, 1u)];
        normal = lerp(asfloat(t00.xyz), normal, k);
        albedo = lerp(asfloat(t10.xyz), albedo, k);
        roughness = lerp(asfloat(t10.w), roughness, k);
        f0 = lerp(asfloat(t01.xyz), f0, k);
        diffuseRoughness = lerp(asfloat(t01.w), diffuseRoughness, k);
        f90 = lerp(asfloat(t11.xyz), f90, k);
    }
    const uint op = MATERIALS_OVERLAY_LAYER_OP & 0xFFFFu;
    const float thickness = max(asfloat(MATERIALS_OVERLAY_LAYER_THICKNESS), 0.0f);
    target[b] = uint4(asuint(normal), asuint(coverage));
    target[b + uint2(1u, 0u)] = uint4(asuint(albedo), asuint(roughness));
    target[b + uint2(0u, 1u)] = uint4(asuint(f0), asuint(diffuseRoughness));
    target[b + uint2(1u, 1u)] = uint4(asuint(f90), op | (f32tof16(thickness) << 16u));
}
#endif
