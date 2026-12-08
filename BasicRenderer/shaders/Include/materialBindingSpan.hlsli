#ifndef MATERIAL_BINDING_SPAN_HLSLI
#define MATERIAL_BINDING_SPAN_HLSLI

// Material binding spans (docs/material/Slab_Implementation_Plan.md P3.3; CPU: include/BasicRenderer/Materials/
// MaterialBindingSpans.h). A material's textures beyond the fixed slots are a run of entries in
// Materials::Rows::BindingSpans, named by its slab row (SlabMaterialInfo bindingSpanOffset, bindingSpanCount,
// bindingSpanRoleMask). Entries are sorted by role, one a role, so a role's entry is at the number of lower roles the mask
// holds: no search.
//
// Roles 0-5 are the OpenPBR coat/fuzz textures. Material evaluation (VisUtilEvaluate.hlsl defines
// MATERIAL_EVAL_BINDING_SPANS) takes them from the span instead of the OpenPBR row (ApplyMaterialBindingSpan). Roles 8-31
// are a slab program's own textures, for programs that read them.

#include "include/structs.hlsli"
#include "MaterialsShaders/include/slabBindingSpan.hlsli"

MaterialBindingSpanEntry LoadMaterialBindingSpanEntry(uint index)
{
    StructuredBuffer<MaterialBindingSpanEntry> spans =
        ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Rows::BindingSpans)];
    return spans[index];
}

// The role's entry of the slot's span; found is false when the span does not bind the role.
MaterialBindingSpanEntry LoadMaterialBinding(SlabMaterialInfo slab, uint role, out bool found)
{
    found = MaterialBindingSpanHasRole(slab.bindingSpanRoleMask, role);
    MaterialBindingSpanEntry entry = (MaterialBindingSpanEntry)0;
    entry.descriptorIndex = MATERIAL_BINDING_INVALID_INDEX;
    entry.samplerIndex = MATERIAL_BINDING_INVALID_INDEX;
    if (found)
    {
        entry = LoadMaterialBindingSpanEntry(slab.bindingSpanOffset + MaterialBindingSpanIndex(slab.bindingSpanRoleMask, role));
    }
    return entry;
}

// The OpenPBR coat/fuzz texture bindings, from the span: the span is authoritative, so a role it does not bind has no
// texture even when the row names one (BR_MATERIAL_BINDING_SPAN_ONLY clears the row's to prove the path).
void ApplyMaterialBindingSpan(SlabMaterialInfo slab, inout OpenPBRMaterialInfo info)
{
    bool found;
    MaterialBindingSpanEntry e;

    e = LoadMaterialBinding(slab, MATERIAL_BINDING_ROLE_COAT_COLOR, found);
    info.coatColorTextureIndex = e.descriptorIndex;
    info.coatColorSamplerIndex = e.samplerIndex;
    info.coatColorStreamingTextureID = e.streamingTextureID;
    if (found) { info.coatColorUvSetIndex = MaterialBindingEntryUvSet(e); info.coatColorChannels = MaterialBindingEntryChannels(e); }

    e = LoadMaterialBinding(slab, MATERIAL_BINDING_ROLE_COAT_WEIGHT, found);
    info.coatWeightTextureIndex = e.descriptorIndex;
    info.coatWeightSamplerIndex = e.samplerIndex;
    info.coatWeightStreamingTextureID = e.streamingTextureID;
    if (found) { info.coatWeightUvSetIndex = MaterialBindingEntryUvSet(e); info.coatWeightChannel = MaterialBindingEntryChannel(e, 0u); }

    e = LoadMaterialBinding(slab, MATERIAL_BINDING_ROLE_COAT_ROUGHNESS, found);
    info.coatRoughnessTextureIndex = e.descriptorIndex;
    info.coatRoughnessSamplerIndex = e.samplerIndex;
    info.coatRoughnessStreamingTextureID = e.streamingTextureID;
    if (found) { info.coatRoughnessUvSetIndex = MaterialBindingEntryUvSet(e); info.coatRoughnessChannel = MaterialBindingEntryChannel(e, 0u); }

    e = LoadMaterialBinding(slab, MATERIAL_BINDING_ROLE_FUZZ_COLOR, found);
    info.fuzzColorTextureIndex = e.descriptorIndex;
    info.fuzzColorSamplerIndex = e.samplerIndex;
    info.fuzzColorStreamingTextureID = e.streamingTextureID;
    if (found) { info.fuzzColorUvSetIndex = MaterialBindingEntryUvSet(e); info.fuzzColorChannels = MaterialBindingEntryChannels(e); }

    e = LoadMaterialBinding(slab, MATERIAL_BINDING_ROLE_FUZZ_WEIGHT, found);
    info.fuzzWeightTextureIndex = e.descriptorIndex;
    info.fuzzWeightSamplerIndex = e.samplerIndex;
    info.fuzzWeightStreamingTextureID = e.streamingTextureID;
    if (found) { info.fuzzWeightUvSetIndex = MaterialBindingEntryUvSet(e); info.fuzzWeightChannel = MaterialBindingEntryChannel(e, 0u); }

    e = LoadMaterialBinding(slab, MATERIAL_BINDING_ROLE_FUZZ_ROUGHNESS, found);
    info.fuzzRoughnessTextureIndex = e.descriptorIndex;
    info.fuzzRoughnessSamplerIndex = e.samplerIndex;
    info.fuzzRoughnessStreamingTextureID = e.streamingTextureID;
    if (found) { info.fuzzRoughnessUvSetIndex = MaterialBindingEntryUvSet(e); info.fuzzRoughnessChannel = MaterialBindingEntryChannel(e, 0u); }
}

#endif // MATERIAL_BINDING_SPAN_HLSLI
