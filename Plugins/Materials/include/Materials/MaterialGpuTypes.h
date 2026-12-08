#ifndef MATERIALS_MATERIAL_GPU_TYPES_H
#define MATERIALS_MATERIAL_GPU_TYPES_H

// The materials module's GPU layouts, one definition read by its C++ and its shaders (staged as
// MaterialsShaders/include/MaterialGpuTypes.h). Structured-buffer rows use HLSL's structured layout (4-byte packing, which the C++
// structs below match). A host publishes the rows; the module defines what they hold.

#ifdef __cplusplus
#include <cstdint>
namespace materials::gpu {
using uint = uint32_t;
#endif

// The slab instance row (res::Rows::Slab; BasicRenderer: PerMaterialSlabCB), indexed by the material slot beside
// the host's other per-material rows. programId 0 names no program.
struct SlabMaterialInfo
{
    uint programId;           // the program registry's id; 0: none
    uint programTemplate;     // slab::ProgramTemplate material evaluation writes
    uint tier;                // tier index of what evaluation writes (0: one closure, 1: two, 2: four)
    uint closureCount;        // closures evaluation stores for a fully covered pixel
    uint topologyHashLow;     // slab::TopologyHash of the program, for inspection and reports
    uint topologyHashHigh;
    // The material's binding span: rows of the host's binding span table (res::Rows::BindingSpans);
    // offset 0 and count 0 when it binds nothing beyond the fixed slots.
    uint bindingSpanOffset;
    uint bindingSpanCount;
    uint bindingSpanRoleMask; // bit r: role r is bound, at index popcount(mask & ((1 << r) - 1)) of the span
    // Closure 0's registered kind (P5b.5; SlabCore/SlabKinds.h, ids 16-31), 0 for none: evaluation writes it to the header's
    // extension field and extensionRecord (the kind's EncodeRecord of the material's parameters) to materials.surface.slab-ext.
    uint extensionKind;
    uint pad0;
    uint pad1;
    uint extensionRecord[4];
};

#ifdef __cplusplus
static_assert(sizeof(SlabMaterialInfo) == 64, "SlabMaterialInfo is 64 bytes in HLSL's structured layout");
} // namespace materials::gpu
#endif

#endif // MATERIALS_MATERIAL_GPU_TYPES_H
