#ifndef CLOD_STRUCTS_HLSLI
#define CLOD_STRUCTS_HLSLI

struct MeshInstanceClodOffsets
{
    uint clodMeshMetadataIndex;
};

MeshInstanceClodOffsets LoadCLodOffsetsForDrawRecord(InstanceDrawRecordBuffer record)
{
    StructuredBuffer<MeshInstanceClodOffsets> clodOffsets =
        ResourceDescriptorHeap[ResourceDescriptorIndex(CLod::Offsets)];
    return clodOffsets[record.clodOffsetIndex];
}

MeshInstanceClodOffsets LoadCLodOffsetsForDraw(uint drawRecordIndex)
{
    return LoadCLodOffsetsForDrawRecord(LoadInstanceDrawRecord(drawRecordIndex));
}

struct CLodMeshMetadata
{
    uint groupsBase;
    uint segmentsBase;
    uint lodNodesBase;
    uint rootNode; // global node index to start traversal from
    uint groupChunkTableBase;
    uint groupChunkTableCount;
    uint pageMapBase; // global offset into GroupPageMap buffer for this mesh
    uint lodLevelInfoBase;
    uint lodLevelCount;
    uint maxDepth;
    uint assemblyTransformBase;
    uint assemblyTransformCount;
    uint assemblyInstanceBase;
    uint assemblyInstanceCount;
    uint assemblyBoneRemapBase;
    uint assemblyBoneRemapCount;
    uint nodeSkinningInfoBase;
    uint nodeSkinningInfoCount;
    uint nodeBoneIndexBase;
    uint nodeBoneIndexCount;
    uint nodeBoneLimit;
    uint meshIdentityLo;
    uint meshIdentityHi;
    uint materialSlotCount; // >1: descriptors store a material slot (word 15)
    float4 coarseCutSphere; // Object space, enclosing every group.
    float coarseCutRefineError; // Largest error of any group finer than the coarsest level; negative if there are none.
    float coarseCutMinError; // Smallest error of a coarsest level group.
    uint vertexFlags; // the host's vertex layout flags (VERTEX_*), as the mesh's pages and skinning take them
    uint meshFlags; // CLOD_MESH_FLAG_*
    uint vertexByteSize; // the host's vertex stride
    uint numVertices; // the host mesh's vertex count
    uint2 pad0;
};

static const uint CLOD_MESH_FLAG_PART_PORTAL_ROOT = 1u << 0;

struct ClusterLODNodeSkinningInfo
{
    uint boneListOffset;
    uint boneCountAndFlags;
};

static const uint CLOD_NODE_SKINNING_FLAG_OVERFLOW = 1u << 0;
static const uint CLOD_NODE_SKINNING_FLAG_COARSE_FALLBACK = 1u << 1;
static const uint CLOD_NODE_BONE_LIMIT_HARD_MAX = 64u;
uint CLodNodeBoneCount(ClusterLODNodeSkinningInfo info) { return info.boneCountAndFlags & 0xFFFFu; }
uint CLodNodeSkinningFlags(ClusterLODNodeSkinningInfo info) { return info.boneCountAndFlags >> 16u; }

struct CLodHierarchyLevelInfo
{
    uint rootNode;
    uint nodeRangeOffset;
    uint nodeRangeCount;
    uint pad0;
};

// GPU-visible page table entry - maps a virtual page ID to a slab + byte offset.
struct PageTableEntry
{
    uint slabIndex;
    uint slabByteOffset;
};

static const uint CLOD_PAGE_ATTRIBUTE_NORMAL = 1u << 0;
static const uint CLOD_PAGE_ATTRIBUTE_JOINTS = 1u << 1;
static const uint CLOD_PAGE_ATTRIBUTE_WEIGHTS = 1u << 2;
static const uint CLOD_PAGE_ATTRIBUTE_COLOR = 1u << 3;
static const uint CLOD_PAGE_ATTRIBUTE_TANGENT_FRAME = 1u << 4;
static const uint CLOD_PAGE_ATTRIBUTE_UV_REMAP = 1u << 5; // stage 6 step 2: UV remap blocks (clodUvRemap.hlsli)
static const uint CLOD_PAGE_ATTRIBUTE_NORMAL_SPREAD = 1u << 6; // stage 6 step 3: normal spread blocks (clodNormalSpread.hlsli)
// Host words (ClusterLODBuilderSettings::clusterHostWord): uint[meshletCount] right after the core descriptors, which shifts every
// later stream. Read them with CLodLoadMeshletHostWord (clodPageAccess.hlsli).
static const uint CLOD_PAGE_ATTRIBUTE_HOST_WORDS = 1u << 7;

static const uint CLOD_POSITION_FORMAT_FLOAT3 = 1u;
static const uint CLOD_POSITION_FORMAT_FLOAT3_STRIDE_BYTES = 12u;

static const uint CLOD_CLUSTER_KIND_TRIANGLE = 0u;
static const uint CLOD_CLUSTER_KIND_VOXEL = 1u;
static const uint CLOD_CLUSTER_CULL_FLAG_ANIMATED = 1u << 0;
static const uint CLOD_CLUSTER_CULL_FLAG_BONE_OVERFLOW = 1u << 1;
static const uint CLOD_CLUSTER_CULL_FLAG_RIGID_COMPONENT = 1u << 2;
static const uint CLOD_TRIANGLE_PAGE_MAGIC = 0x4C435254u;
static const uint CLOD_VOXEL_PAGE_MAGIC = 0x4C435856u;

struct CLodClusterCullHeader
{
    float4 bounds;
    uint payloadBase;
    uint primitiveCountAndRefinedGroup;
    uint boneListOffset;
    uint kindFlagsAndBoneCount; // kind:8 | flags:8 | boneCount:16
};

struct CLodClusterPagePrefix
{
    uint formatAndKind;
    uint clusterCount;
    uint descriptorOffset;
    uint boneIndexStreamOffset;
};

CLodClusterPagePrefix CLodLoadClusterPagePrefix(uint slabDescriptorIndex, uint pageByteOffset)
{
    ByteAddressBuffer slab = ResourceDescriptorHeap[NonUniformResourceIndex(slabDescriptorIndex)];
    const uint4 words = slab.Load4(pageByteOffset);
    CLodClusterPagePrefix prefix;
    prefix.formatAndKind = words.x;
    prefix.clusterCount = words.y;
    prefix.descriptorOffset = words.z;
    prefix.boneIndexStreamOffset = words.w;
    return prefix;
}

uint CLodClusterCullKind(CLodClusterCullHeader header) { return header.kindFlagsAndBoneCount & 0xFFu; }
uint CLodClusterCullFlags(CLodClusterCullHeader header) { return (header.kindFlagsAndBoneCount >> 8u) & 0xFFu; }
uint CLodClusterCullBoneCount(CLodClusterCullHeader header) { return header.kindFlagsAndBoneCount >> 16u; }

// Embedded at byte 0 of each page-tile. Simplified header.
// 16 x uint32 = 64 bytes.
// Keep these serialized byte offsets named at partial load sites so it is
// immediately clear which members a specialized reader fetches.
#define CLOD_PAGE_HEADER_FORMAT_AND_KIND_BYTE_OFFSET                  0u
#define CLOD_PAGE_HEADER_MESHLET_COUNT_BYTE_OFFSET                    4u
#define CLOD_PAGE_HEADER_DESCRIPTOR_OFFSET_BYTE_OFFSET                8u
#define CLOD_PAGE_HEADER_BONE_INDEX_STREAM_OFFSET_BYTE_OFFSET        12u
#define CLOD_PAGE_HEADER_COMPRESSED_POSITION_QUANT_EXP_BYTE_OFFSET   16u
#define CLOD_PAGE_HEADER_ATTRIBUTE_MASK_BYTE_OFFSET                  20u
#define CLOD_PAGE_HEADER_UV_SET_COUNT_BYTE_OFFSET                    24u
#define CLOD_PAGE_HEADER_UV_DESCRIPTOR_OFFSET_BYTE_OFFSET            28u
#define CLOD_PAGE_HEADER_POSITION_BITSTREAM_OFFSET_BYTE_OFFSET       32u
#define CLOD_PAGE_HEADER_NORMAL_ARRAY_OFFSET_BYTE_OFFSET             36u
#define CLOD_PAGE_HEADER_COLOR_ARRAY_OFFSET_BYTE_OFFSET              40u
#define CLOD_PAGE_HEADER_JOINT_ARRAY_OFFSET_BYTE_OFFSET              44u
#define CLOD_PAGE_HEADER_WEIGHT_ARRAY_OFFSET_BYTE_OFFSET             48u
#define CLOD_PAGE_HEADER_UV_BITSTREAM_DIRECTORY_OFFSET_BYTE_OFFSET   52u
#define CLOD_PAGE_HEADER_TRIANGLE_STREAM_OFFSET_BYTE_OFFSET          56u
#define CLOD_PAGE_HEADER_TANGENT_FRAME_ARRAY_OFFSET_BYTE_OFFSET      60u

struct CLodPageHeader
{
    uint formatAndKind;                // [0] common page magic/kind
    uint meshletCount;                 // [1] common cluster count
    uint descriptorOffset;             // [2] common descriptor offset
    uint boneIndexStreamOffset;        // [3] common bone stream offset
    uint compressedPositionQuantExp;   // [4]
    uint attributeMask;                // [5]
    uint uvSetCount;                   // [6]
    uint uvDescriptorOffset;           // [7]
    uint positionBitstreamOffset;      // [8]
    uint normalArrayOffset;            // [9]
    uint colorArrayOffset;             // [10]
    uint jointArrayOffset;             // [11]
    uint weightArrayOffset;            // [12]
    uint uvBitstreamDirectoryOffset;   // [13]
    uint triangleStreamOffset;         // [14]
    uint tangentFrameArrayOffset;      // [15]
};

// Per-meshlet descriptor. Self-contained stream offsets, bounds, and LOD metadata.
// 16 x uint32 = 64 bytes = 4 x Load4.
struct CLodMeshletDescriptor
{
    float4 bounds;                    // [0-3] common culling sphere
    uint positionBitOffset;           // [4] common payload base
    uint triangleCountAndRefinedGroup;// [5] common primitive count/refined group
    uint boneListOffset;              // [6] common bone-list offset
    uint boneCount;                   // [7] common bounded bone count
    uint vertexAttributeOffset;       // [8] triangle payload tail
    uint triangleByteOffset;          // [9]
    int  minQx;                       // [10]
    int  minQy;                       // [11]
    int  minQz;                       // [12]
    uint bitsAndVertexCount;          // [13]
    uint sourceGroupLocalIndex;       // [14]
    // [15] The part-local material slot: a palette index for meshes built with material slots, 0 for every other mesh.
    // Host words are in the page's host-word array (CLOD_PAGE_ATTRIBUTE_HOST_WORDS), not here.
    uint materialSlot;
};

// Word 15: the cluster's part-local material slot (0 for a mesh without material slots).
uint CLodDescriptorMaterialSlot(CLodMeshletDescriptor d)
{
    return d.materialSlot;
}

// Per-(meshlet, uv-set) descriptor. 8 x uint32 = 32 bytes = 2 x Load4.
struct CLodMeshletUvDescriptor
{
    uint uvBitOffset;                 // [0] bit offset into this UV set's page-local bitstream
    float uvMinU;                     // [1]
    float uvMinV;                     // [2]
    float uvScaleU;                   // [3]
    float uvScaleV;                   // [4]
    uint uvBits;                      // [5] bitsU:8 | bitsV:8
    uint reserved0;                   // [6]
    uint reserved1;                   // [7]
};

// Helper functions to unpack CLodMeshletDescriptor fields
uint CLodDescBitsX(CLodMeshletDescriptor desc) { return desc.bitsAndVertexCount & 0xFFu; }
uint CLodDescBitsY(CLodMeshletDescriptor desc) { return (desc.bitsAndVertexCount >> 8u) & 0xFFu; }
uint CLodDescBitsZ(CLodMeshletDescriptor desc) { return (desc.bitsAndVertexCount >> 16u) & 0xFFu; }
uint CLodDescVertexCount(CLodMeshletDescriptor desc) { return (desc.bitsAndVertexCount >> 24u) & 0xFFu; }
uint CLodDescTriangleCount(CLodMeshletDescriptor desc) { return desc.triangleCountAndRefinedGroup & 0xFFFFu; }
int  CLodDescRefinedGroupId(CLodMeshletDescriptor desc) { return (int)(desc.triangleCountAndRefinedGroup >> 16u) - 1; }
uint CLodDescBoneCount(CLodMeshletDescriptor desc) { return desc.boneCount >> 16u; }
CLodClusterCullHeader CLodMeshletCullHeader(CLodMeshletDescriptor desc)
{
    CLodClusterCullHeader header;
    header.bounds = desc.bounds;
    header.payloadBase = desc.positionBitOffset;
    header.primitiveCountAndRefinedGroup = desc.triangleCountAndRefinedGroup;
    header.boneListOffset = desc.boneListOffset;
    header.kindFlagsAndBoneCount = desc.boneCount;
    return header;
}
uint CLodUvDescBitsU(CLodMeshletUvDescriptor desc) { return desc.uvBits & 0xFFu; }
uint CLodUvDescBitsV(CLodMeshletUvDescriptor desc) { return (desc.uvBits >> 8u) & 0xFFu; }

float3 CLodLoadPagePosition(
    ByteAddressBuffer slab,
    uint positionFormat,
    uint positionStreamBase,
    uint positionByteOffset,
    uint meshletLocalVertex)
{
    if (positionFormat != CLOD_POSITION_FORMAT_FLOAT3)
    {
        return float3(0.0f, 0.0f, 0.0f);
    }

    const uint addr = positionStreamBase + positionByteOffset + meshletLocalVertex * CLOD_POSITION_FORMAT_FLOAT3_STRIDE_BYTES;
    return asfloat(slab.Load3(addr));
}

// Runtime-filled entry: maps group-local page index to physical slab location.
struct GroupPageMapEntry
{
    uint slabDescriptorIndex; // Descriptor-heap index of the slab BAB
    uint slabByteOffset;      // Byte offset of page start in slab
    uint ownerMeshMetadataIndex;
    uint ownerPageMapBase;
};

struct CLodStreamingRequest
{
    uint groupGlobalIndex;
    uint meshInstanceIndex;
    uint reserved; // zero
    uint viewId; // low 16 bits: viewId, high 16 bits: quantized priority
};

struct CLodStreamingRuntimeState
{
    uint activeGroupScanCount;
    uint unloadAfterFrames;
    uint activeGroupsBitsetWordCount;
    uint pad2;
};
struct ClodBounds
{
    float4 centerAndRadius; // xyz = center, w = radius
    float error; // simplification error in mesh space
};

struct ClusterLODGroupSegment
{
    int refinedGroup; // -1 => terminal meshlets bucket
    uint firstMeshletInPage; // page-local start meshlet index
    uint meshletCount;
    uint pageIndex; // mesh-local page-map index
};

struct ClusterLODGroup
{
    ClodBounds bounds; // center/radius/error
    
    uint firstMeshlet;
    uint meshletCount;
    int depth;

    uint partIndex; // GPU copy: the CLodMeshMetadata row of the part that owns this group (CPU: firstGroupVertex)
    // GPU copy: the group's measured geometric error channel, mesh units (CPU: groupVertexCount). bounds.error when the mesh has
    // no error channels. See CLodGroupSelectionError and docs/clod-simplification-validation.md, "Stage 3".
    float measuredGeometricError;
    uint firstSegment;
    uint segmentCount;

    // GPU copy: the group's appearance error channel, mesh units (CPU: terminalSegmentCount). 0 without error channels.
    float appearanceError;
    uint flags;
    uint pageMapBase; // first mesh-local page-map slot owned by this group
    uint pageCount;   // number of group-owned page-map slots / streamable pages
    int parentGroupId; // mesh-local group index of the parent group (-1 for root)
    float maxParentError; // max error of any parent group that refines into this group
    float representationError; // voxel payload quality/diagnostic error; builder uses it to derive cut boundaries
    int branchGroupId; // shared group of a forked DAG: its voxel-branch shadow record (GPU copy: global), or -1
};

static const uint CLOD_NODE_INTERNAL = 0u;
static const uint CLOD_NODE_VOXEL_LEAF = 1u;
static const uint CLOD_NODE_SEGMENT_LEAF = 2u;
static const uint CLOD_NODE_INSTANCE_ROOT = 3u;
static const uint CLOD_ASSEMBLY_TRANSFORM_SENTINEL = 0xFFFFFFFFu;
static const uint CLOD_ASSEMBLY_BONE_REMAP_SENTINEL = 0xFFFFFFFFu;
static const uint CLOD_ASSEMBLY_MAX_STACK_DEPTH = 8u;
static const uint CLOD_ASSEMBLY_INSTANCE_FLAG_PART_PORTAL = 1u << 31;

struct ClusterLODAssemblyTransform
{
    float4 row0;
    float4 row1;
    float4 row2;
};

struct ClusterLODAssemblyInstance
{
    uint targetRootNode;
    uint transformIndex;
    uint flags;
    uint stackDepth;
};

struct ClusterLODAssemblyBoneRemap
{
    uint remapIndexBase;
    uint remapIndexCount;
    uint flags;
    uint reserved;
};

struct CLodRuntimeAssemblyTransform
{
    float4 modelRow0;
    float4 modelRow1;
    float4 modelRow2;
    float4 prevModelRow0;
    float4 prevModelRow1;
    float4 prevModelRow2;
};

static const uint CLOD_GROUP_FLAG_IS_VOXEL = 1u << 0;
static const uint CLOD_GROUP_FLAG_IS_ASSEMBLY_PROXY = 1u << 1;
static const uint CLOD_GROUP_FLAG_IS_ASSEMBLY_VOXEL = 1u << 2;
static const uint CLOD_GROUP_FLAG_MERGE_CHILD = 1u << 3; // streaming parent is parentGroupId (ClusterLODShaderTypes.h)
// Forked DAGs (ClusterLODShaderTypes.h): branch-only groups, and the voxel-branch boundary records of shared groups.
static const uint CLOD_GROUP_FLAG_BRANCH_TRIANGLE = 1u << 4;
static const uint CLOD_GROUP_FLAG_BRANCH_VOXEL = 1u << 5;
static const uint CLOD_GROUP_FLAG_BRANCH_SHADOW = 1u << 6;
// Bits 7-8, 9-10 and 11 hold build diagnostics no shader reads (CLOD_GROUP_SIMPLIFY_METHOD_*, CLOD_GROUP_SIMPLIFY_VALIDATION_*,
// CLOD_GROUP_FLAG_SIMPLIFY_REPLACED, ClusterLODShaderTypes.h).
static const uint CLOD_GROUP_VOXEL_MATERIAL_SLOT_SHIFT = 16u; // a voxel group's material slot (ClusterLODShaderTypes.h)

static const uint CLOD_VOXEL_STATIC_BONE_INDEX = 0xFFFFFFFFu;
static const uint CLOD_VOXEL_MAX_CUBES_PER_CLUSTER = 128u;
static const uint CLOD_VOXEL_CLUSTER_FLAG_HAS_SKINNED_CUBES =
    CLOD_CLUSTER_CULL_FLAG_ANIMATED << 8u;

struct CLodVoxelClusterRecord
{
    float4 bounds;
    uint firstCube;
    uint cubeCount;
    uint reserved2;
    uint flags;
    float4 aabbMinAndVoxelWidth;
    uint resolution;
    float2 uvDensity;
    int refinedGroup;
};

struct CLodVoxelCubeRecord
{
    uint cubeCoord; // x:10 | y:10 | z:10 in 4x4x4-cell cube coordinates
    uint dominantBoneIndex;
    uint2 occupancyMask;
    float opacitySum;
    uint firstAttribute;
    int refinedGroup;
    uint activeBounds; // minX/Y/Z and maxX/Y/Z packed as 2-bit local cell coordinates
};

uint3 CLodVoxelDecodeCubeCoord(uint packedCoord)
{
    return uint3(
        packedCoord & 0x3FFu,
        (packedCoord >> 10u) & 0x3FFu,
        (packedCoord >> 20u) & 0x3FFu);
}

struct CLodVoxelAttributeSample
{
    float4 sggxAxisAndSigmas;
    float opacity;
    float2 uv;
};

struct CLodVoxelRasterQueueDescriptors
{
    uint rigidWorkRecordsUAVDescriptorIndex;
    uint rigidWorkRecordCounterUAVDescriptorIndex;
    uint skinnedWorkRecordsUAVDescriptorIndex;
    uint skinnedWorkRecordCounterUAVDescriptorIndex;
    uint workRecordCapacity;
    uint pad0;
    uint pad1;
    uint pad2;
};

struct CLodVoxelRasterWorkRecord
{
    uint visibleClusterIndex;
    uint instanceIndex;
    uint viewId;
    uint assemblyTransformIndex;
    uint skinningInstanceSlot;
    uint slabDescriptorIndex;
    uint slabByteOffset;
    uint cubeRecordsOffset;
    uint firstCube;
    uint cubeCount;
    uint assemblyTransformBase;
    uint assemblyBoneRemapBase;
    uint assemblyBoneRemapCount;
    float4 aabbMinAndVoxelWidth;
};

struct CLodVoxelRasterDispatchCommand
{
    uint dispatchX;
    uint dispatchY;
    uint dispatchZ;
};

static const uint CLOD_VOXEL_CLUSTER_RECORD_STRIDE = 64u;
static const uint CLOD_VOXEL_CUBE_RECORD_STRIDE = 32u;
static const uint CLOD_VOXEL_ATTRIBUTE_SAMPLE_STRIDE = 28u;
static const uint CLOD_VOXEL_ATTRIBUTE_SAMPLES_COMPACT = 0u;

struct CLodVoxelPageHeader
{
    uint formatAndKind;
    uint clusterCount;
    uint descriptorOffset;
    uint boneIndexStreamOffset;
    uint cubeCount;
    uint cubeRecordsOffset;
    uint attributeSamplesOffset;
    uint attributeSamplesPerCube;
    uint clusterRecordStride;
    uint cubeRecordStride;
    uint attributeSampleStride;
    uint firstCluster;
    uint firstCube;
    uint reserved0;
    uint reserved1;
    uint reserved2;
};

GroupPageMapEntry CLodLoadVoxelPageMapEntry(CLodMeshMetadata metadata, ClusterLODGroup group, uint pageIndex)
{
    StructuredBuffer<GroupPageMapEntry> pageMap = ResourceDescriptorHeap[ResourceDescriptorIndex(CLod::GroupPageMap)];
    return pageMap[pageIndex]; // segments and groups name page-map slots globally
}

CLodVoxelPageHeader CLodLoadVoxelPageHeader(uint slabDescriptorIndex, uint pageByteOffset)
{
    ByteAddressBuffer slab = ResourceDescriptorHeap[NonUniformResourceIndex(slabDescriptorIndex)];
    uint4 d0 = slab.Load4(pageByteOffset + 0u);
    uint4 d1 = slab.Load4(pageByteOffset + 16u);
    uint4 d2 = slab.Load4(pageByteOffset + 32u);
    uint4 d3 = slab.Load4(pageByteOffset + 48u);
    CLodVoxelPageHeader header;
    header.formatAndKind = d0.x;
    header.clusterCount = d0.y;
    header.descriptorOffset = d0.z;
    header.boneIndexStreamOffset = d0.w;
    header.cubeCount = d1.x;
    header.cubeRecordsOffset = d1.y;
    header.attributeSamplesOffset = d1.z;
    header.attributeSamplesPerCube = d1.w;
    header.clusterRecordStride = d2.x;
    header.cubeRecordStride = d2.y;
    header.attributeSampleStride = d2.z;
    header.firstCluster = d2.w;
    header.firstCube = d3.x;
    header.reserved0 = d3.y;
    header.reserved1 = d3.z;
    header.reserved2 = d3.w;
    return header;
}

CLodVoxelClusterRecord CLodLoadVoxelClusterFromPage(uint slabDescriptorIndex, uint pageByteOffset, uint descriptorOffset, uint pageLocalClusterIndex)
{
    ByteAddressBuffer slab = ResourceDescriptorHeap[NonUniformResourceIndex(slabDescriptorIndex)];
    uint addr = pageByteOffset + descriptorOffset + pageLocalClusterIndex * CLOD_VOXEL_CLUSTER_RECORD_STRIDE;
    uint4 d0 = slab.Load4(addr + 0u);
    uint4 d1 = slab.Load4(addr + 16u);
    uint4 d2 = slab.Load4(addr + 32u);
    uint4 d3 = slab.Load4(addr + 48u);
    CLodVoxelClusterRecord cluster;
    cluster.bounds = asfloat(d0);
    cluster.firstCube = d1.x;
    cluster.cubeCount = d1.y;
    cluster.reserved2 = d1.z;
    cluster.flags = d1.w;
    cluster.aabbMinAndVoxelWidth = asfloat(d2);
    cluster.resolution = d3.x;
    cluster.uvDensity = asfloat(d3.yz);
    cluster.refinedGroup = asint(d3.w);
    return cluster;
}

CLodVoxelCubeRecord CLodLoadVoxelCubeFromPage(uint slabDescriptorIndex, uint pageByteOffset, uint cubeRecordsOffset, uint pageLocalCubeIndex)
{
    ByteAddressBuffer slab = ResourceDescriptorHeap[NonUniformResourceIndex(slabDescriptorIndex)];
    uint addr = pageByteOffset + cubeRecordsOffset + pageLocalCubeIndex * CLOD_VOXEL_CUBE_RECORD_STRIDE;
    uint4 d0 = slab.Load4(addr + 0u);
    uint4 d1 = slab.Load4(addr + 16u);
    CLodVoxelCubeRecord cube;
    cube.cubeCoord = d0.x;
    cube.dominantBoneIndex = d0.y;
    cube.occupancyMask = d0.zw;
    cube.opacitySum = asfloat(d1.x);
    cube.firstAttribute = d1.y;
    cube.refinedGroup = asint(d1.z);
    cube.activeBounds = d1.w;
    return cube;
}

bool CLodVoxelClusterHasSkinnedCubes(CLodVoxelClusterRecord cluster)
{
    return (cluster.flags & CLOD_VOXEL_CLUSTER_FLAG_HAS_SKINNED_CUBES) != 0u;
}

CLodClusterCullHeader CLodVoxelCullHeader(CLodVoxelClusterRecord cluster)
{
    CLodClusterCullHeader header;
    header.bounds = cluster.bounds;
    header.payloadBase = cluster.firstCube;
    header.primitiveCountAndRefinedGroup =
        (cluster.cubeCount & 0xFFFFu) | ((uint(cluster.refinedGroup + 1) & 0xFFFFu) << 16u);
    header.boneListOffset = cluster.reserved2;
    header.kindFlagsAndBoneCount = cluster.flags;
    return header;
}

bool CLodTryLoadVoxelPageForSegment(
    CLodMeshMetadata metadata,
    ClusterLODGroup group,
    ClusterLODGroupSegment segment,
    out GroupPageMapEntry pageEntry,
    out CLodVoxelPageHeader pageHeader)
{
    pageEntry = (GroupPageMapEntry)0;
    pageHeader = (CLodVoxelPageHeader)0;
    if ((group.flags & CLOD_GROUP_FLAG_IS_VOXEL) == 0u ||
        group.pageCount == 0u ||
        segment.meshletCount == 0u ||
        segment.pageIndex < group.pageMapBase ||
        segment.pageIndex >= group.pageMapBase + group.pageCount)
    {
        return false;
    }

    pageEntry = CLodLoadVoxelPageMapEntry(metadata, group, segment.pageIndex);
    pageHeader = CLodLoadVoxelPageHeader(pageEntry.slabDescriptorIndex, pageEntry.slabByteOffset);
    if (pageHeader.formatAndKind != CLOD_VOXEL_PAGE_MAGIC)
    {
        return false;
    }

    return segment.firstMeshletInPage + segment.meshletCount <= pageHeader.clusterCount;
}

CLodVoxelAttributeSample CLodLoadVoxelAttributeSampleFromPage(GroupPageMapEntry pageEntry, CLodVoxelPageHeader pageHeader, CLodVoxelCubeRecord cube, uint localCellIndex)
{
    CLodVoxelAttributeSample sample;
    sample.sggxAxisAndSigmas = float4(0.0f, 0.0f, 1.0e-4f, 0.5f);
    sample.opacity = 0.0f;
    sample.uv = float2(0.0f, 0.0f);

    if (localCellIndex >= 64u)
    {
        return sample;
    }

    const uint localCellBit = localCellIndex < 32u
        ? (1u << localCellIndex)
        : (1u << (localCellIndex - 32u));
    const bool occupied = localCellIndex < 32u
        ? ((cube.occupancyMask.x & localCellBit) != 0u)
        : ((cube.occupancyMask.y & localCellBit) != 0u);
    if (!occupied)
    {
        return sample;
    }

    uint localAttributeIndex = localCellIndex;
    if (pageHeader.attributeSamplesPerCube == CLOD_VOXEL_ATTRIBUTE_SAMPLES_COMPACT)
    {
        const uint lowerMask = localCellIndex < 32u
            ? (localCellIndex == 0u ? 0u : ((1u << localCellIndex) - 1u))
            : 0xFFFFFFFFu;
        const uint upperMask = localCellIndex < 32u
            ? 0u
            : ((localCellIndex - 32u) == 0u ? 0u : ((1u << (localCellIndex - 32u)) - 1u));
        localAttributeIndex = countbits(cube.occupancyMask.x & lowerMask) +
            countbits(cube.occupancyMask.y & upperMask);
    }

    ByteAddressBuffer slab = ResourceDescriptorHeap[NonUniformResourceIndex(pageEntry.slabDescriptorIndex)];
    const uint attributeIndex = cube.firstAttribute + localAttributeIndex;
    const uint attributeStride = pageHeader.attributeSampleStride != 0u ? pageHeader.attributeSampleStride : CLOD_VOXEL_ATTRIBUTE_SAMPLE_STRIDE;
    const uint addr = pageEntry.slabByteOffset + pageHeader.attributeSamplesOffset + attributeIndex * attributeStride;
    sample.sggxAxisAndSigmas = asfloat(slab.Load4(addr));
    sample.opacity = asfloat(slab.Load(addr + 16u));
    sample.uv = asfloat(slab.Load2(addr + 20u));
    return sample;
}

// Replay buffer: one physical buffer split into independently sized regions.
// Node/meshlet replay are always present; Reyes split/dice replay are consumed by the WG Reyes experiment.
static const uint CLOD_REPLAY_NODE_REGION_SIZE_BYTES     = 8u * 1024u * 1024u;
static const uint CLOD_REPLAY_MESHLET_REGION_SIZE_BYTES  = 36u * 1024u * 1024u;
static const uint CLOD_REPLAY_REYES_SPLIT_REGION_SIZE_BYTES = 8u * 1024u * 1024u;
static const uint CLOD_REPLAY_REYES_DICE_REGION_SIZE_BYTES  = 8u * 1024u * 1024u;
static const uint CLOD_REPLAY_MESHLET_REGION_OFFSET      = CLOD_REPLAY_NODE_REGION_SIZE_BYTES;
static const uint CLOD_REPLAY_REYES_SPLIT_REGION_OFFSET  =
    CLOD_REPLAY_MESHLET_REGION_OFFSET + CLOD_REPLAY_MESHLET_REGION_SIZE_BYTES;
static const uint CLOD_REPLAY_REYES_DICE_REGION_OFFSET   =
    CLOD_REPLAY_REYES_SPLIT_REGION_OFFSET + CLOD_REPLAY_REYES_SPLIT_REGION_SIZE_BYTES;
static const uint CLOD_REPLAY_BUFFER_SIZE_BYTES =
    CLOD_REPLAY_REYES_DICE_REGION_OFFSET + CLOD_REPLAY_REYES_DICE_REGION_SIZE_BYTES;

static const uint CLOD_NODE_REPLAY_STRIDE_BYTES    = 16u;  // 4 uints (TraverseNodeRecord)
static const uint CLOD_CLUSTER_RUN_RECORD_STRIDE_BYTES = 28u;
static const uint CLOD_MESHLET_REPLAY_STRIDE_BYTES = CLOD_CLUSTER_RUN_RECORD_STRIDE_BYTES;
static const uint CLOD_REYES_SPLIT_REPLAY_STRIDE_BYTES = 60u; // sizeof(CLodReyesSplitQueueEntry)
static const uint CLOD_REYES_DICE_REPLAY_STRIDE_BYTES  = 68u; // sizeof(CLodReyesDiceQueueEntry)

static const uint CLOD_NODE_REPLAY_CAPACITY    = CLOD_REPLAY_NODE_REGION_SIZE_BYTES / CLOD_NODE_REPLAY_STRIDE_BYTES;
static const uint CLOD_MESHLET_REPLAY_CAPACITY = CLOD_REPLAY_MESHLET_REGION_SIZE_BYTES / CLOD_MESHLET_REPLAY_STRIDE_BYTES;
static const uint CLOD_REYES_SPLIT_REPLAY_CAPACITY = CLOD_REPLAY_REYES_SPLIT_REGION_SIZE_BYTES / CLOD_REYES_SPLIT_REPLAY_STRIDE_BYTES;
static const uint CLOD_REYES_DICE_REPLAY_CAPACITY  = CLOD_REPLAY_REYES_DICE_REGION_SIZE_BYTES / CLOD_REYES_DICE_REPLAY_STRIDE_BYTES;

struct CLodReplayBufferState
{
    uint nodeWriteCount;
    uint meshletWriteCount;
    uint nodeDropped;
    uint meshletDropped;
    uint visibleClusterCombinedCount;
    uint reyesSplitWriteCount;
    uint reyesDiceWriteCount;
    uint reyesSplitDropped;
    uint reyesDiceDropped;
    uint shadowWorkDropped; // CLodNoteVirtualShadowWorkDropped
};

struct CLodViewDepthSRVIndex
{
    uint cameraBufferIndex;
    uint linearDepthSRVIndex;
    uint pad0;
    uint pad1;
};

struct CLodNodeGpuInput
{
    uint entrypointIndex;
    uint numRecords;
    uint64_t recordsAddress;
    uint64_t recordStride;
};

struct CLodMultiNodeGpuInput
{
    uint numNodeInputs;
    uint pad0;
    uint64_t nodeInputsAddress;
    uint64_t nodeInputStride;
};

// Shared software-raster launch constants.
// Both compute and work-graph paths use one 128-thread group per cluster.
#define SW_RASTER_THREADS            128
#define SW_RASTER_GROUPS_PER_CLUSTER 1
#define SW_RASTER_MAX_VERTS          128

// Clusters per group of the compute software raster's indirect dispatch (and of the dynamic wind
// skin cache passes, which share its arguments). Each lane loads one cluster's setup, so the setup's
// chain of dependent loads runs for all of them at once instead of on one lane per cluster.
// At most SW_CLUSTER_RASTER_THREADS (32).
#ifndef SW_RASTER_CLUSTERS_PER_GROUP
#define SW_RASTER_CLUSTERS_PER_GROUP 4
#endif

// Batched work graph record for software rasterization of small clusters.
// Broadcasting node: ClusterCull accumulates up to SW_BATCH_MAX_CLUSTERS
// cluster indices per record. SWRaster reads full VisibleCluster data from
// the visible clusters buffer via indirection.
#define SW_BATCH_MAX_CLUSTERS 8

struct SWRasterBatchRecord
{
    uint3 dispatchGrid : SV_DispatchGrid; // (numClusters, 1, 1)
    uint numClusters;                       // 1..SW_BATCH_MAX_CLUSTERS
    uint clusterIndices[SW_BATCH_MAX_CLUSTERS]; // unsorted visible cluster buffer indices
};

// Compute software-raster compaction sidecar. Kept separate from the packed
// cluster payload so raster-only setup data does not disturb its 16-byte stride.
struct CLodSoftwareRasterMapping
{
    uint unsortedClusterIndex;
    uint skinningInstanceSlot;
};

#endif // CLOD_STRUCTS_HLSLI
