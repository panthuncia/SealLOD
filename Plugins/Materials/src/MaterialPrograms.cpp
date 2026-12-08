#include <Materials/MaterialPrograms.h>

#include <SlabCore/SlabKinds.h>
#include <SlabCore/SlabProgram.h>

namespace materials {

ProgramSelection LowerProgram(const slab::SlabGraph& graph)
{
    ProgramSelection selection;
    selection.programTemplate = static_cast<uint32_t>(slab::ProgramTemplate::Single);
    selection.category = ProgramCategory::FallbackSingle;
    const slab::ProgramTemplate programTemplate = slab::AnalyzeProgram(graph).programTemplate;
    switch (programTemplate) {
    case slab::ProgramTemplate::Single:
    case slab::ProgramTemplate::SingleCoverage:
    case slab::ProgramTemplate::Layer:
    case slab::ProgramTemplate::Layer2:
        selection.programTemplate = static_cast<uint32_t>(programTemplate);
        selection.category = ProgramCategory::Slab;
        break;
    default:
        break;
    }
    if (selection.programTemplate == static_cast<uint32_t>(slab::ProgramTemplate::Layer)) {
        selection.closureCount = 2u;
    } else if (selection.programTemplate == static_cast<uint32_t>(slab::ProgramTemplate::Layer2)) {
        selection.closureCount = 3u;
    }
    selection.tier = selection.closureCount == 1u ? 0u : (selection.closureCount == 2u ? 1u : 2u);
    selection.topologyHash = slab::TopologyHash(graph);
    // A registered closure kind (P5b.5) is stored as closure 0's extension: the description lowers it onto the base slab only.
    for (const slab::SlabDesc& s : graph.slabs) {
        if (slab::IsRegisteredKindId(static_cast<uint32_t>(s.kind))) {
            selection.extensionKind = static_cast<uint32_t>(s.kind);
            selection.extensionRecord = s.kindRecord;
            break;
        }
    }
    return selection;
}

gpu::SlabMaterialInfo MakeSlabRow(const ProgramSelection& selection)
{
    gpu::SlabMaterialInfo row{};
    row.programTemplate = selection.programTemplate;
    row.tier = selection.tier;
    row.closureCount = selection.closureCount;
    row.topologyHashLow = static_cast<uint32_t>(selection.topologyHash);
    row.topologyHashHigh = static_cast<uint32_t>(selection.topologyHash >> 32u);
    row.extensionKind = selection.extensionKind;
    for (size_t i = 0; i < 4; ++i) row.extensionRecord[i] = selection.extensionRecord[i];
    return row;
}

} // namespace materials
