// The terrain module's frame reset entries (TerrainShaders/TerrainRvt.hlsl) for RenderingModuleGpuTests, which renames the one it
// wants to CSMain on the command line. The program compiler's slot scan does not run here: a slot name is its heap index, in
// the order of the test's TerrainSlot.
#define ResourceDescriptorIndex(name) (name)
#define OptionalResourceDescriptorIndex(name) (name)
namespace Terrain
{
    enum Slot : uint
    {
        RvtInfo, RvtClipInfos, RvtPageTable, RvtPageKeys, RvtPhysicalPageOwner, RvtPhysicalPageAtlas, RvtRequestMasks, RvtCounters,
        RvtStats, Sets, Frame,
        // Named by entries the test does not run.
        LayerRefs, Layers, Regions, StochasticLayers, WeightBlocks, RvtAlbedoAtlas, RvtHeightAtlas, RvtMaterialAtlas, RvtNormalAtlas,
        RvtEncodeDispatchArgs, RvtGenerateDispatchArgs, RvtGenerationList, RvtHeightResidentCache, RvtRequestList, RvtScratchAlbedo,
        RvtScratchMaterial, RvtScratchNormal
    };
}
#include "TerrainShaders/TerrainRvt.hlsl"
