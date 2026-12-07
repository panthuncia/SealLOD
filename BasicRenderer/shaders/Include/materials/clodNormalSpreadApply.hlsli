#ifndef BR_CLOD_NORMAL_SPREAD_APPLY_HLSLI
#define BR_CLOD_NORMAL_SPREAD_APPLY_HLSLI

// BasicRenderer's part of CLod normal spread: applying a sample's spread (ClodFetchNormalSpread) to BR's MaterialInputs, with
// the BR material diagnostics. CLod's part (the block layout, its load and the roughness widening) is
// CLodShaders/include/clodNormalSpread.hlsli.

#include "CLodShaders/include/clodFetch.hlsli"

// Widens the specular and coat roughness of a CLod surface by its cluster's stored normal spread, scaled by
// clodNormalSpreadRoughnessScale and capped at clodNormalSpreadRoughnessCap times the lobe's own variance (PerFrameBuffer).
// Clusters without a block, and a scale or cap of 0 (binaries that still write those words as padding), leave them as they are.
void CLodApplyNormalSpread(ClodGeometrySample geo, inout MaterialInputs materialInputs)
{
#if CLOD_NORMAL_SPREAD
    ConstantBuffer<PerFrameBuffer> spreadFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    // Diagnostics (clodDebugMaterialRoughness / clodDebugMaterialMetallic): a uniform material, to judge specular appearance.
    // Stored plus one, 0 off.
    if (spreadFrame.clodDebugMaterialRoughnessPlusOne > 0.5f)
    {
        materialInputs.roughness = spreadFrame.clodDebugMaterialRoughnessPlusOne - 1.0f;
    }
    if (spreadFrame.clodDebugMaterialMetallicPlusOne > 0.5f)
    {
        materialInputs.metallic = spreadFrame.clodDebugMaterialMetallicPlusOne - 1.0f;
    }
    const float scale = spreadFrame.clodNormalSpreadRoughnessScale;
    if (!(scale > 0.0f))
    {
        return;
    }
    const float v = scale * ClodFetchNormalSpread(geo);
    if (v > 0.0f)
    {
        const float cap = max(spreadFrame.clodNormalSpreadRoughnessCap, 0.0f);
        materialInputs.roughness = CLodWidenPerceptualRoughness(materialInputs.roughness, v, cap);
        materialInputs.coatRoughness = CLodWidenPerceptualRoughness(materialInputs.coatRoughness, v, cap);
    }
#endif
}

#endif // BR_CLOD_NORMAL_SPREAD_APPLY_HLSLI
