// An object that has a tree in the wind (skeleton 0) and a rig that plays a clip (skeleton 1): which row poses each, what rays may draw
// of them, and what sphere a node is culled with. All three have to be answered by skeleton, not by object.
//   The tree's clusters are posed by the row that the wind writes, and are at rest where it wrote none (too far away).
//   The rig's clusters are posed by the row of its own placement; the wind writes none for it.
//   A node of the tree is culled by its bind sphere, grown by the wind's reach. A node of the rig, and one with bones of both, holds
//   where the clip puts it.
//   The compute raster takes a vertex's joint without its skeleton: from a merged cluster of any skeleton, and from a part with a bone list.
//   Controls: an object without the wind has its rows at its own slot, and a tree alone is posed by the wind.
// The kernel is production text: clodHostDeformation.hlsli's functions and CLodResolveAnimatedNodeCullSphereForPose.
// WARP with BR_GPU_TESTS_WARP=1. Returns 0 pass, 1 bug, 2 broken control or setup.
#include <bit>
#include <cmath>
#include <cstdio>
#include <exception>

#include "limits_args_kernel.h"
#include "vsm6_shader_text.h"

namespace {

using namespace limits_test;

constexpr uint32_t kNone = 0xFFFFFFFFu, kTransient = 8u; // the first row of the wind's, instead of 65,536
constexpr float kBindX = 5.0f, kBindRadius = 100.0f, kReach = 2.0f, kClipX = 1000.0f;

enum Buffer : uint32_t { kInfos, kPlacements, kDraws, kMatrices, kCaseRows, kResults };

// Rows. Of the CPU: a tree's 0, a rig's 1. Of the wind: placement records 0 and 1 are the mixed object near the camera, 2 and 3 the one
// far away, 4 a tree alone.
struct Case {
	const char* name;
	uint32_t draw, sourceRow, slot;
	uint32_t row, leavesRest;
	float reachesX; // of the node with the bones of this slot
	bool control;
};
constexpr Case kCases[] = {
	{ "tree alone", 2u, 0u, 0u, kTransient + 4u, 0u, kBindX + kBindRadius + kReach, true },
	{ "rig of an object without wind", 3u, 1u, 0u, 1u, 1u, kBindX + kBindRadius + kClipX, true },
	{ "tree beside a rig", 0u, 0u, 0u, kTransient + 0u, 0u, kBindX + kBindRadius + kReach, false },
	{ "rig beside a tree", 0u, 0u, 1u, 1u, 1u, kBindX + kBindRadius + kClipX, false },
	{ "tree beside a rig, far away", 1u, 0u, 0u, kNone, 0u, kBindX + kBindRadius, false },
	{ "rig beside a tree, far away", 1u, 0u, 1u, 1u, 1u, kBindX + kBindRadius + kClipX, false },
	{ "node with bones of both", 0u, 0u, 2u, kNone, 0u, kBindX + kBindRadius + kClipX, false }, // slot 2: both; has no row of its own
};
constexpr uint32_t kCaseCount = static_cast<uint32_t>(std::size(kCases)), kResultWords = 4u;

const char* const kScene = R"(
#define ResourceDescriptorIndex(name) (name)
#define SKINNING_TRANSIENT_SLOT_BASE 8u
namespace Builtin
{
	static const uint InstanceDrawRecordBuffer = 4u;
	static const uint SkinnedAssemblyPlacements = 2u;
	namespace SkeletonResources
	{
		static const uint SkinningInstanceInfo = 0u;
		static const uint BoneTransforms = 6u;
	}
}
typedef row_major float4x4 SkinningMatrix;
struct InstanceDrawRecordBuffer { uint skinnedAssemblyPlacementIndex; };
)";

// What the node test takes from CLod's pages: node n has the bones of skeleton n, node 2 those of both.
const char* const kNodes = R"(
struct ClodBoundingSphere { float4 sphere; };
struct CLodMeshMetadata { uint pad; };
struct CLodJointName { uint word; };
struct CLodNodeBones { uint count; uint flags; uint node; };
struct CLodAssemblyPlacement { uint skinBase; uint boneRemapBase; uint boneRemapCount; };
static const uint CLOD_ASSEMBLY_TRANSFORM_SENTINEL = 0xFFFFFFFFu;
uint CLodJointNameJoint(CLodJointName name) { return name.word & 0x3FFFFFu; }
uint CLodJointNameSlot(CLodJointName name) { return name.word >> 22u; }
bool CLodTryFindPageNodeBones(uint name, out CLodNodeBones bones)
{
	bones.count = name == 2u ? 2u : 1u;
	bones.flags = 0u;
	bones.node = name;
	return true;
}
uint CLodLoadPageNodeBone(CLodNodeBones bones, uint bone) { return (bones.node == 2u ? bone : bones.node) << 22u; }
CLodAssemblyPlacement CLodLoadAssemblyPlacement(uint name) { return (CLodAssemblyPlacement)0; }
uint CLodLoadAssemblyBoneRemapIndex(uint index) { return index; }
void CLodTelemetryExplicitNodeBoneCount(uint count) {}
uint CLodLoadAssemblyTransform(uint name) { return 0u; }
uint CLodInvertAssemblyTransform(uint transform) { return 0u; }
float4x4 CLodAssemblyTransformToMatrix(uint transform) { return float4x4(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1); }
float4x4 ConvertExpandedSkinMatrixToAssemblyLocal(float4x4 skin, uint name) { return skin; }
float SkinningMaxAxisScale_RowVector(float4x4 skin) { return 1.0f; }
#define ClodSkinningInfo SkinningInstanceGPUInfo
#define ClodHostIsValidSkinningSlot(slot) IsValidSkinningInstanceSlot(slot)
#define ClodHostLoadSkinningInfo(slot) LoadSkinningInstanceInfo(slot)
#define ClodHostSkinSourceBoneCount(info) info.sourceBoneCount
#define ClodHostSkinMatrixOffset(info) info.transformOffsetMatrices
#define ClodHostSkinPrevMatrixOffset(info) info.previousTransformOffsetMatrices
#define ClodHostSkinBoneIndex(info, jointIndex) (jointIndex)
)";

const char* const kMain = R"(
[numthreads(1, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
	StructuredBuffer<uint3> cases = ResourceDescriptorHeap[8];
	RWStructuredBuffer<uint> results = ResourceDescriptorHeap[11];
	const uint draw = cases[id.x].x, sourceRow = cases[id.x].y, slot = cases[id.x].z;
	const uint row = slot < 2u ? ClodHostSkinningRow(ClodHostFirstSkinningRow(draw, sourceRow), slot) : 0xFFFFFFFFu;
	ClodBoundingSphere bounds;
	const uint kind = CLodResolveAnimatedNodeCullSphereForPose(
		slot, float4(BIND_X, 0.0f, 0.0f, BIND_RADIUS), (CLodMeshMetadata)0, draw, sourceRow, CLOD_ASSEMBLY_TRANSFORM_SENTINEL, false, bounds);
	results[id.x * 4u + 0u] = row;
	results[id.x * 4u + 1u] = ClodHostSkinningRowLeavesRest(row) ? 1u : 0u;
	results[id.x * 4u + 2u] = kind;
	results[id.x * 4u + 3u] = asuint(bounds.sphere.x + bounds.sphere.w);
}
)";

std::string Kernel() {
	const std::string structs = ReadText(BR_SHADER_STRUCTS), host = ReadText(HOST_DEFORMATION), bounds = ReadText(CULLING_BOUNDS);
	const std::string nodes = ReadText(CLOD_STRUCTS);
	std::string text = kScene;
	text += vsm_review::Block(structs, "struct SkinnedAssemblyPlacementBuffer") + vsm_review::Block(structs, "struct SkinningInstanceGPUInfo");
	text += vsm_review::Line(structs, "static const uint SkinningInstanceFlag_ProceduralWindType");
	for (const char* head : { "bool IsValidSkinningInstanceSlot(", "uint ClodHostBoneMatrixCount(", "float4x4 ClodHostLoadBoneMatrix(",
			 "SkinningInstanceGPUInfo LoadSkinningInstanceInfo(", "float ClodHostSkinReach(", "uint ClodHostFirstSkinningRow(",
			 "uint ClodHostSkinningRow(", "bool ClodHostSkinningRowLeavesRest(" }) {
		text += vsm_review::Block(host, head);
	}
	text += kNodes;
	text += "#define BIND_X " + std::to_string(kBindX) + "\n#define BIND_RADIUS " + std::to_string(kBindRadius) + "\n";
	for (const char* line : { "static const uint CLOD_NODE_SKINNING_FLAG_OVERFLOW", "static const uint CLOD_NODE_SKINNING_FLAG_COARSE_FALLBACK",
			 "static const uint CLOD_NODE_SKINNING_FLAG_STATIC_PARTS", "static const uint CLOD_NODE_BONE_LIMIT_HARD_MAX" }) {
		text += vsm_review::Line(nodes, line);
	}
	text += Between(bounds, "static const uint CLOD_NODE_CULL_STATIC_BIND_POSE", "static const uint CLOD_MESHLET_BOUNDS_STATIC");
	text += vsm_review::Block(ReadText(MERGE_SPHERE), "void CLodMergeBoundingSphere(");
	return text + vsm_review::Block(bounds, "uint CLodResolveAnimatedNodeCullSphereForPose(") + kMain;
}

// A merged cluster's vertices name joint 3 of skeleton 1, a part's vertices bone 0 of its list, which is joint 3 too.
const char* const kRasterScene = R"(
static const uint CLOD_PAGE_ATTRIBUTE_WEIGHTS = 1u, CLOD_PAGE_ATTRIBUTE_JOINTS = 2u;
struct SkinningInfluences { uint4 joints0, joints1; float4 weights0, weights1; };
struct CLodRasterCluster
{
	uint vertexAttributeOffset, attributeMask, pageByteOffset, weightArrayOffset, jointArrayOffset;
	uint activeBoneRemapIndexCount, activeBoneRemapIndexBase, singleRemappedJoint;
};
float4 LoadFloat4(uint at, ByteAddressBuffer slab) { return asfloat(slab.Load4(at)); }
uint4 LoadUint4(uint at, ByteAddressBuffer slab) { return slab.Load4(at); }
uint CLodJointOfName(uint name) { return name & 0x3FFFFFu; }
uint CLodLoadAssemblyBoneRemapIndex(uint index) { return 3u; }
)";
const char* const kRasterMain = R"(
[numthreads(1, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
	ByteAddressBuffer slab = ResourceDescriptorHeap[0];
	RWStructuredBuffer<uint> results = ResourceDescriptorHeap[3];
	CLodRasterCluster cluster = (CLodRasterCluster)0;
	cluster.attributeMask = CLOD_PAGE_ATTRIBUTE_WEIGHTS | CLOD_PAGE_ATTRIBUTE_JOINTS;
	cluster.jointArrayOffset = 128u;
	cluster.activeBoneRemapIndexCount = id.x / 2u; // none, one, two
	cluster.singleRemappedJoint = 3u;
	// Vertices 0 and 1: one bone, two bones; 2 and 3 the same as bones of a list.
	const SkinningInfluences got = CLodRasterLoadSkinning(cluster, slab, (id.x & 1u) + (id.x < 2u ? 0u : 2u));
	results[id.x] = (id.x & 1u) == 0u ? got.joints0.x : got.joints0.y;
}
)";

int RasterJoints() {
	std::vector<uint32_t> slab(64);
	const uint32_t one = std::bit_cast<uint32_t>(1.0f), half = std::bit_cast<uint32_t>(0.5f), name = (1u << 22u) | 3u;
	for (uint32_t vertex = 0; vertex < 4u; ++vertex) {
		uint32_t* const weights = slab.data() + vertex * 8u;
		uint32_t* const joints = slab.data() + 32u + vertex * 8u;
		weights[0] = vertex % 2u == 0u ? one : half;
		weights[1] = vertex % 2u == 0u ? 0u : half;
		joints[0] = joints[1] = vertex < 2u ? name : 0u;
	}
	Gpu gpu;
	gpu.MakeWords(0, 64u, 0u);
	gpu.Write(0, slab);
	gpu.MakeWords(1, 6u);
	const std::string raster = ReadText(RASTER_CLUSTER);
	const auto pipeline = gpu.Compile("motion_raster_joints", "CSMain", std::string(kRasterScene) + vsm_review::Block(raster, "uint CLodRasterResolveAssemblyBone(") +
		vsm_review::Block(raster, "SkinningInfluences CLodRasterLoadSkinning(") + kRasterMain, {});
	gpu.Run(pipeline.Get(), {}, { 6u, 1u, 1u });
	const std::vector<uint32_t> got = gpu.Read(1);
	for (uint32_t i = 0; i < 6u; ++i) {
		if (got[i] == 3u) continue;
		std::printf("raster, %u bones in the list, %s: expected joint 3, got %u\n", i / 2u, i % 2u == 0u ? "one influence" : "two influences", got[i]);
		if (i >= 2u) return 2;
		std::printf("BUG motion-mixed: merged clusters of a second skeleton are posed by joints that do not exist\n");
		return 1;
	}
	return 0;
}

int Run() {
	if (const int result = RasterJoints()) return result;
	// SkinningInstanceGPUInfo: matrices, inverse bind, inverse skin, bones, flags, pad0, previous matrices, scene id, remap (2), source bones, LOD.
	const auto info = [](uint32_t matrix, uint32_t bones, uint32_t flags, float reach) {
		return std::vector<uint32_t>{ matrix, 0u, 0u, bones, flags, std::bit_cast<uint32_t>(reach), matrix, 0u, kNone, 0u, 1u, 0u };
	};
	std::vector<uint32_t> infos;
	const auto addInfo = [&](std::vector<uint32_t> words) { infos.insert(infos.end(), words.begin(), words.end()); };
	addInfo(info(0u, 1u, 3u, kReach)); // the tree's type
	addInfo(info(1u, 1u, 1u, 0.0f));   // the rig
	while (infos.size() < size_t{ kTransient } * 12u) addInfo(info(0u, 0u, 0u, 0.0f));
	for (const bool written : { true, false, false, false, true }) addInfo(info(2u, written ? 1u : 0u, written ? 3u : 0u, kReach));

	std::vector<uint32_t> placements;
	for (const uint32_t type : { 0u, 1u, 0u, 1u, 0u }) placements.insert(placements.end(), { 0u, type, 0u, 1u, 0u, 0u, 0u, 0u, 0u, 0u, kNone, 0u });

	// Column by column, as SkeletonManager uploads them: DXC reads a StructuredBuffer of a row_major typedef that way.
	std::vector<uint32_t> matrices;
	for (const float x : { 0.0f, kClipX, 1.0f }) {
		for (int i = 0; i < 16; ++i) matrices.push_back(std::bit_cast<uint32_t>(i == 3 ? x : i % 5 == 0 ? 1.0f : 0.0f));
	}
	std::vector<uint32_t> cases;
	for (const Case& test : kCases) cases.insert(cases.end(), { test.draw, test.sourceRow, test.slot });

	Gpu gpu;
	const auto make = [&](Buffer buffer, const std::vector<uint32_t>& words, uint32_t stride) {
		gpu.MakeWords(buffer, static_cast<uint32_t>(words.size()), stride);
		gpu.Write(buffer, words);
	};
	make(kInfos, infos, 12u);
	make(kPlacements, placements, 12u);
	make(kDraws, { 0u, 2u, 4u, kNone }, 1u); // by draw, its object's first placement record
	make(kMatrices, matrices, 16u);
	make(kCaseRows, cases, 3u);
	gpu.MakeWords(kResults, kCaseCount * kResultWords);
	const auto pipeline = gpu.Compile("motion_poses_of_mixed_assets", "CSMain", Kernel(), {});
	gpu.Run(pipeline.Get(), {}, { kCaseCount, 1u, 1u });
	const std::vector<uint32_t> results = gpu.Read(kResults);

	bool controls = true, mixed = true;
	for (uint32_t i = 0; i < kCaseCount; ++i) {
		const Case& test = kCases[i];
		const uint32_t* const got = results.data() + size_t{ i } * kResultWords;
		const float reachesX = std::bit_cast<float>(got[3]);
		// 1: explicit bounds. No larger than 1/16 more than needed.
		const bool bounded = got[2] == 1u && reachesX >= test.reachesX - 0.01f && reachesX <= test.reachesX + 0.07f * kBindRadius;
		if (got[0] == test.row && got[1] == test.leavesRest && bounded) continue;
		std::printf("%s: expected row %d, leaves rest %u, node up to x = %g; got %d, %u, %g (kind %u)\n", test.name, static_cast<int>(test.row),
			test.leavesRest, test.reachesX, static_cast<int>(got[0]), got[1], reachesX, got[2]);
		(test.control ? controls : mixed) = false;
	}
	if (!controls) {
		std::printf("CONTROL broken\n");
		return 2;
	}
	std::printf(mixed ? "PASS\n" : "BUG motion-mixed: a tree or a rig of one object is posed or culled as the other\n");
	return mixed ? 0 : 1;
}

} // namespace

int main() {
	try {
		return Run();
	} catch (const std::exception& e) {
		std::printf("CONTROL broken: %s\n", e.what());
		return 2;
	}
}
