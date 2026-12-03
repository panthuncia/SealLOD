#pragma once

#include <cstdint>
#include <memory>

#include "Resources/Buffers/Buffer.h"
#include "Resources/PixelBuffer.h"

namespace br::hair {

// The plugin's pooled buffers (HairCapacities rows each) and the hair visibility target. The groom arrays hold every
// loaded asset back to back; a HairInstanceGPU names an asset's rows by their bases. The struct is replaced, not edited,
// when the target is made again at a new resolution: the passes compare the pointer to know they must declare again.
struct HairGpuBuffers {
    std::shared_ptr<org::Buffer> clusters;           // HairClusterHeader
    std::shared_ptr<org::Buffer> aggregates;         // HairClusterAggregate, parallel to clusters
    std::shared_ptr<org::Buffer> strands;            // HairStrandRecord
    std::shared_ptr<org::Buffer> rootBindings;       // HairRootBinding, parallel to strands
    std::shared_ptr<org::Buffer> guideBindings;      // HairGuideBinding
    std::shared_ptr<org::Buffer> guideStrandIndices; // uint, parallel to guideBindings; groom-relative strand indices
    std::shared_ptr<org::Buffer> points;             // HairPackedPoint
    std::shared_ptr<org::Buffer> instances;          // HairInstanceGPU
    std::shared_ptr<org::Buffer> frameState;         // HairFrameGPU, one row
    std::shared_ptr<org::Buffer> rootCheckList;      // HairRootCheckSample: the roots a self-check asks for
    std::shared_ptr<org::Buffer> rootCheck;          // HairRootFramePair, parallel to it, written by the root-check pass
    std::shared_ptr<org::Buffer> counters;           // uint, HAIR_COUNTER_COUNT rows, incremented on the GPU
    std::shared_ptr<org::Buffer> visibleClusters;    // HairVisibleCluster, written by the select pass
    std::shared_ptr<org::Buffer> poolVertices;       // HairPoolVertex, written by the evaluate pass
    std::shared_ptr<org::Buffer> poolSegmentIds;     // uint, parallel to poolVertices: the segment a row starts
    // uint2 per pool row, written by the shade pass on the layered path: the vertex's lit colour as three half floats
    // (hairShading.hlsli's HairPackColor).
    std::shared_ptr<org::Buffer> poolColors;
    // uint: the pool rows the rasterizer marked this frame, gathered by the shade-list pass for the shade pass to light.
    std::shared_ptr<org::Buffer> shadeList;
    std::shared_ptr<org::Buffer> probe;              // uint: the probe pass's header and rows (HairRuntimeGPUTypes.h)
    // The culled rasterizer (hairRasterCulled.hlsl): the first pass's items, each pool row's late chunks, the first
    // pass's dispatch arguments, and the frame each cluster of each instance last drew a pixel in.
    std::shared_ptr<org::Buffer> rasterItems;
    std::shared_ptr<org::Buffer> poolLate;
    std::shared_ptr<org::Buffer> rasterArgs;
    std::shared_ptr<org::Buffer> clusterSeen;
    // The density volumes (the layered path's self-shadowing): HairVolumeGPU, one row per instance row, uploaded every
    // frame; their voxels, uint, cleared and filled by the voxelize pass; and each instance's scatter table,
    // HAIR_SCATTER_TABLE_ROWS rows of HairScatterRow, uploaded when its material changes.
    std::shared_ptr<org::Buffer> volumes;
    std::shared_ptr<org::Buffer> volumeVoxels;
    std::shared_ptr<org::Buffer> scatterTables;
    // Shadow casting (hairShadow.hlsl): the clusters the shadow view keeps (HairVisibleCluster) with the clipmaps each
    // is drawn into (uint, parallel), and their evaluated strands: a second, smaller pool with its segment ids.
    std::shared_ptr<org::Buffer> shadowClusters;
    std::shared_ptr<org::Buffer> shadowClusterMasks;
    std::shared_ptr<org::Buffer> shadowPoolVertices;
    std::shared_ptr<org::Buffer> shadowPoolSegmentIds;
    // Simulation.
    std::shared_ptr<org::Buffer> guidePointRanges;   // HairGuidePointRange, parallel to guideBindings
    // HairGuidePoint: the guide state of the instances that hold rows (HairInstanceGPU::guidePointBase), written by the
    // simulate and guide-level passes.
    std::shared_ptr<org::Buffer> guidePoints;
    // Step S11d: the scene's colliders (HairSceneColliderGPU, the CPU's), their state this frame (HairColliderStateGPU, the collider
    // pass's) and the instances' lists of them (uint, HAIR_MAX_COLLIDERS_PER_INSTANCE an instance, HAIR_COLLIDER_LIST_*).
    std::shared_ptr<org::Buffer> sceneColliders;
    std::shared_ptr<org::Buffer> colliders;
    std::shared_ptr<org::Buffer> colliderLists;
    std::shared_ptr<org::Buffer> simFrame;           // HairSimFrameGPU, one row
    std::shared_ptr<org::Buffer> simMetrics;         // uint, HAIR_SIM_METRIC_COUNT rows per instance
    // float4x4: the model the frame before bound (step S10e), per instance and then (step S11d) per entity a collider follows.
    std::shared_ptr<org::Buffer> simPrevious;
    // float4, five per guide state row: the rod solver's factors between its sweeps (hairRod.hlsli), within one dispatch.
    std::shared_ptr<org::Buffer> simScratch;
    // float4, two per guide state row: the rod solver's material frames, this frame's and the previous one's (hairRod.hlsli).
    std::shared_ptr<org::Buffer> guideFrames;
    std::shared_ptr<org::Buffer> guideDebug;  // float4 a guide (instance guideBase + rank): the guide view's live metrics (step S4f)
    std::shared_ptr<org::Buffer> guideMetric; // float a guide (asset guideBase + rank): a metric loaded from a file (step S4f)
    std::shared_ptr<org::Buffer> guideRestPoints; // float4 per guide rest row: the guides' own rest points, groom space (step S4f)
    std::shared_ptr<org::Buffer> guideRodRest; // HairGuideRodRest: the rod solver's rest state, per asset (HairInstanceGPU::guideRestBase)
    std::shared_ptr<org::Buffer> simGroups;          // HairSimGroup: the frame's simulation thread groups
    // Step S7: the rigs. HairGuideConstraint by guide (asset guideBase + rank) and HairTie by asset (HairInstanceGPU::tieBase).
    std::shared_ptr<org::Buffer> guideConstraints;
    std::shared_ptr<org::Buffer> ties;
    // The collective grid (step S5): every simulated instance's cells (int32, HAIR_GRID_CHANNELS a cell, filled by the grid
    // pass, read by the next frame's simulate pass) and HairGridStateGPU per instance row.
    std::shared_ptr<org::Buffer> simGrid;
    std::shared_ptr<org::Buffer> gridState;
    std::shared_ptr<org::Buffer> gridAir; // stage 4 M1: float a grid cell, its transmittance (hairGrid.hlsl's HairGridAirCS)
    // Stage 4 M2: the air field's working rows, two float4 a grid cell (hairAir.hlsl), for the cells below HairCapacities::airCells
    // (where the instances with a field have their grids).
    std::shared_ptr<org::Buffer> airWork;
    // Step S10b, guide contacts (hairContact.hlsl): HAIR_CONTACT_SLOTS slots of two float4 a contact row (held from frame to frame),
    // two int4 a contact row of loads (impulse and touches, move), the hash's bucket heads (uint, and the node count after them),
    // its nodes (uint4), and each guide's lock radius (float, asset guideBase + rank; GuideContactRadii).
    std::shared_ptr<org::Buffer> contacts;
    std::shared_ptr<org::Buffer> contactLoad;
    std::shared_ptr<org::Buffer> coverPins; // step S11e: Hair.CoverPins
    // Step S15a, the split kernels' state between them (hairSimulateSplitState.hlsli): a guide's thread state (HAIR_SPLIT_THREAD_WORDS uint
    // fields and two float3, each field HairCapacities::splitGroups x 64 rows and a trash row) and a group's record (HAIR_SPLIT_GROUP_WORDS
    // uints a group).
    std::shared_ptr<org::Buffer> splitThreads;
    std::shared_ptr<org::Buffer> splitThreads3;
    std::shared_ptr<org::Buffer> splitGroups;
    // uint: [0] the most parts a guide took this frame, [1] groups the Finish kernel took parts for (read back for the adaptive rounds).
    std::shared_ptr<org::Buffer> splitRounds;
    // uint: the rounds' dispatch arguments (HAIR_SPLIT_ARGS_WORDS, even and odd rounds) and their group lists (3 kinds x 2 parities x
    // HairCapacities::splitGuides / 64).
    std::shared_ptr<org::Buffer> splitArgs0;
    std::shared_ptr<org::Buffer> splitArgs1;
    std::shared_ptr<org::Buffer> splitLists;
    std::shared_ptr<org::Buffer> simOrder; // step S16c: uint, the team kernel's guide order (HAIR_ORDER_*)
    std::shared_ptr<org::Buffer> contactHeads;
    std::shared_ptr<org::Buffer> contactNodes;
    std::shared_ptr<org::Buffer> guideContactRadii;
    // uint, float4 rows as four uints: the simulation trace (hair.trace; HAIR_SIM_TRACE_* in HairRuntimeGPUTypes.h).
    std::shared_ptr<org::Buffer> simTrace;
    // Step S8a's mesh colliders: HairMeshColliderGPU per instance row; the proxies' HairMeshVertexGPU and HairMeshTriangleGPU;
    // float4 a vertex per skinned slot (two slots of HairCapacities::meshVertices); the fields' cells (uint2); and the
    // field pass's scratch (uint a cell, two buffers: the splat's seeds, then the jump flood's ping and pong).
    std::shared_ptr<org::Buffer> meshColliders;
    std::shared_ptr<org::Buffer> meshVertices;
    std::shared_ptr<org::Buffer> meshTriangles;
    std::shared_ptr<org::Buffer> meshSkinned;
    std::shared_ptr<org::Buffer> meshFields;
    std::shared_ptr<org::Buffer> meshScratchA;
    std::shared_ptr<org::Buffer> meshScratchB;
    // The hair visibility target (HairRuntimeGPUTypes.h): R32G32_UInt at the render resolution, read as uint64_t.
    std::shared_ptr<org::PixelBuffer> visibility;
    // The coverage target, the same size: R32_UInt, the summed coverage of the segments over each pixel.
    std::shared_ptr<org::PixelBuffer> coverage;
    // The layered path (HAIR_PATH_LAYERED). The visibility target is a pixel's nearest layer; these are its second and
    // third, the same format.
    std::shared_ptr<org::PixelBuffer> layer1;
    std::shared_ptr<org::PixelBuffer> layer2;
    // R8G8_UNorm, written by the composite: the hair alpha and HAIR_COMPOSITE_INFO_* (the debug views, the probe).
    std::shared_ptr<org::PixelBuffer> compositeInfo;
    // R8_UNorm, written by the composite: the reactive mask the upscaler takes (Extensions/UpscalerReactiveMask.h).
    std::shared_ptr<org::PixelBuffer> reactiveMask;
    // The culled rasterizer's, made with the layered path's. At the render resolution: the coverage behind a pixel's
    // split depth (R32_UInt), the hidden and split depths (R32G32_UInt, read as uint64_t) and the next frame's split
    // depth (R32_UInt). A texel per tile of HAIR_RASTER_TILE_SIZE pixels: the largest hidden depth and the frame a chunk
    // last touched the tile in (R32_UInt each).
    std::shared_ptr<org::PixelBuffer> coverageFar;
    std::shared_ptr<org::PixelBuffer> occlusion;
    std::shared_ptr<org::PixelBuffer> splitGuess;
    std::shared_ptr<org::PixelBuffer> occlusionCoarse;
    std::shared_ptr<org::PixelBuffer> occlusionHint; // each tile's largest hidden depth over the last frames (R32_UInt)
    std::shared_ptr<org::PixelBuffer> tileFlags;
    std::uint32_t visibilityWidth = 0u;
    std::uint32_t visibilityHeight = 0u;
};

} // namespace br::hair
