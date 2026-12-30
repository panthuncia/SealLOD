#include "BoneMergeStudy.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <format>
#include <fstream>
#include <limits>
#include <map>
#include <numbers>
#include <numeric>
#include <random>
#include <set>
#include <stdexcept>
#include <vector>

#include <DirectXMath.h>
#include <spdlog/spdlog.h>

#include <ORGClusterLOD/CLodCache.h>
#include <ORGClusterLOD/CLodCacheStore.h>
#include <ORGClusterLOD/CLodPartView.h>
#include <ORGClusterLOD/ClusterLODMergedMesh.h>

#include "BasicRenderer/Scene/Animation/SkeletonArtifact.h"
#include "BasicRenderer/Streaming/TaskScheduler.h"

using namespace DirectX;
using namespace org::clod;

namespace {

// The bend and the torsion that the default wind profile allows each simulation group, both clamped to this (default.wind.json). A joint
// turns by its bend about one axis and its torsion about another.
constexpr std::array kWindAngles{ 0.12f, 0.16f, 0.22f, 0.28f };
constexpr float kBendAndTorsion = std::numbers::sqrt2_v<float> + 1.0f;

struct Triangle { XMFLOAT3 a, b, c; };

float PointTriangleDistance(FXMVECTOR p, const Triangle& t)
{
	const XMVECTOR a = XMLoadFloat3(&t.a), b = XMLoadFloat3(&t.b), c = XMLoadFloat3(&t.c);
	const auto dot = [](FXMVECTOR x, FXMVECTOR y) { return XMVectorGetX(XMVector3Dot(x, y)); };
	const auto to = [&](FXMVECTOR q) { return XMVectorGetX(XMVector3Length(XMVectorSubtract(p, q))); };
	const auto segment = [&](FXMVECTOR s, FXMVECTOR e) {
		const XMVECTOR d = XMVectorSubtract(e, s);
		const float length = dot(d, d);
		return to(XMVectorAdd(s, XMVectorScale(d, length > 0.0f ? std::clamp(dot(XMVectorSubtract(p, s), d) / length, 0.0f, 1.0f) : 0.0f)));
	};
	const XMVECTOR n = XMVector3Cross(XMVectorSubtract(b, a), XMVectorSubtract(c, a));
	const float area = dot(n, n);
	if (area > 0.0f) {
		const auto inside = [&](FXMVECTOR s, FXMVECTOR e) { return dot(XMVector3Cross(XMVectorSubtract(e, s), XMVectorSubtract(p, s)), n) >= 0.0f; };
		if (inside(a, b) && inside(b, c) && inside(c, a)) return std::fabs(dot(XMVectorSubtract(p, a), n)) / std::sqrt(area);
	}
	return (std::min)({ segment(a, b), segment(b, c), segment(c, a) });
}

// Distances to a surface.
class Surface
{
public:
	explicit Surface(std::vector<Triangle> triangles) : m_triangles(std::move(triangles))
	{
		if (!m_triangles.empty()) Build(0u, static_cast<uint32_t>(m_triangles.size()));
	}
	float Distance(const XMFLOAT3& point) const
	{
		float best = std::numeric_limits<float>::infinity();
		if (m_triangles.empty()) return best;
		const XMVECTOR p = XMLoadFloat3(&point);
		std::array<uint32_t, 64> stack;
		uint32_t size = 0;
		stack[size++] = 0u;
		while (size != 0u) {
			const Node& node = m_nodes[stack[--size]];
			if (BoxDistance(p, node) >= best) continue;
			if (node.count != 0u) {
				for (uint32_t t = node.first; t < node.first + node.count; ++t) best = (std::min)(best, PointTriangleDistance(p, m_triangles[t]));
				continue;
			}
			const bool leftFirst = BoxDistance(p, m_nodes[node.left]) <= BoxDistance(p, m_nodes[node.right]);
			stack[size++] = leftFirst ? node.right : node.left;
			stack[size++] = leftFirst ? node.left : node.right;
		}
		return best;
	}

private:
	struct Node { XMFLOAT3 lo, hi; uint32_t left = 0, right = 0, first = 0, count = 0; };
	static float BoxDistance(FXMVECTOR p, const Node& n)
	{
		const XMVECTOR nearest = XMVectorClamp(p, XMLoadFloat3(&n.lo), XMLoadFloat3(&n.hi));
		return XMVectorGetX(XMVector3Length(XMVectorSubtract(p, nearest)));
	}
	uint32_t Build(uint32_t first, uint32_t count)
	{
		const uint32_t index = static_cast<uint32_t>(m_nodes.size());
		m_nodes.emplace_back();
		XMVECTOR lo = XMVectorReplicate(std::numeric_limits<float>::max()), hi = XMVectorNegate(lo);
		for (uint32_t t = first; t < first + count; ++t) {
			for (const XMFLOAT3* corner : { &m_triangles[t].a, &m_triangles[t].b, &m_triangles[t].c }) {
				lo = XMVectorMin(lo, XMLoadFloat3(corner));
				hi = XMVectorMax(hi, XMLoadFloat3(corner));
			}
		}
		XMStoreFloat3(&m_nodes[index].lo, lo);
		XMStoreFloat3(&m_nodes[index].hi, hi);
		if (count <= 4u) {
			m_nodes[index].first = first;
			m_nodes[index].count = count;
			return index;
		}
		XMFLOAT3 size;
		XMStoreFloat3(&size, XMVectorSubtract(hi, lo));
		const int axis = size.x >= size.y && size.x >= size.z ? 0 : size.y >= size.z ? 1 : 2;
		const auto key = [&](const Triangle& t) { return (&t.a.x)[axis] + (&t.b.x)[axis] + (&t.c.x)[axis]; };
		const auto begin = m_triangles.begin() + first;
		std::nth_element(begin, begin + count / 2u, begin + count, [&](const Triangle& x, const Triangle& y) { return key(x) < key(y); });
		const uint32_t left = Build(first, count / 2u);
		const uint32_t right = Build(first + count / 2u, count - count / 2u);
		m_nodes[index].left = left;
		m_nodes[index].right = right;
		return index;
	}
	std::vector<Triangle> m_triangles;
	std::vector<Node> m_nodes;
};

using Pose = std::vector<XMFLOAT4X4>; // by joint, from the bind pose

// turn: a joint's axis and angle.
template <typename Turn>
Pose MakePose(std::span<const ClusterLODMergeJoint> joints, Turn&& turn)
{
	Pose pose(joints.size());
	std::vector<uint8_t> done(joints.size(), 0u);
	const auto resolve = [&](auto&& self, uint32_t j) -> void {
		if (done[j] != 0u) return;
		done[j] = 1u;
		const auto [axis, angle] = turn(j);
		const XMVECTOR pivot = XMLoadFloat3(&joints[j].pivot);
		XMMATRIX local = XMMatrixTranslationFromVector(XMVectorNegate(pivot)) * XMMatrixRotationAxis(XMLoadFloat3(&axis), angle) * XMMatrixTranslationFromVector(pivot);
		if (joints[j].parent != UINT32_MAX) {
			self(self, joints[j].parent);
			local = local * XMLoadFloat4x4(&pose[joints[j].parent]);
		}
		XMStoreFloat4x4(&pose[j], local);
	};
	for (uint32_t j = 0; j < joints.size(); ++j) resolve(resolve, j);
	return pose;
}

XMFLOAT3 Posed(const XMFLOAT3& position, const ClusterLODMergeInfluences* influences, const Pose* pose)
{
	if (!influences || !pose) return position;
	const XMVECTOR p = XMLoadFloat3(&position);
	XMVECTOR moved = p;
	for (uint32_t k = 0; k < 8u; ++k) {
		if (influences->weights[k] <= 0.0f) continue;
		const XMVECTOR posed = XMVector3TransformCoord(p, XMLoadFloat4x4(&(*pose)[influences->joints[k]]));
		moved = XMVectorAdd(moved, XMVectorScale(XMVectorSubtract(posed, p), influences->weights[k]));
	}
	XMFLOAT3 out;
	XMStoreFloat3(&out, moved);
	return out;
}

std::vector<Triangle> PosedTriangles(const ClusterLODMergeNodeView::Triangles& of, const Pose* pose)
{
	std::vector<XMFLOAT3> positions(of.positions.size());
	for (size_t v = 0; v < positions.size(); ++v) positions[v] = Posed(of.positions[v], of.influences.empty() ? nullptr : &of.influences[v], pose);
	std::vector<Triangle> out;
	for (size_t t = 0; t + 2u < of.indices.size(); t += 3u) out.push_back({ positions[of.indices[t]], positions[of.indices[t + 1u]], positions[of.indices[t + 2u]] });
	return out;
}

struct Distances
{
	double sum = 0.0;
	float most = 0.0f;
	std::vector<float> all;
	void Add(float d)
	{
		sum += d;
		most = (std::max)(most, d);
		all.push_back(d);
	}
	float Percentile(double p)
	{
		if (all.empty()) return 0.0f;
		const size_t at = (std::min)(all.size() - 1u, static_cast<size_t>(p * static_cast<double>(all.size())));
		std::nth_element(all.begin(), all.begin() + static_cast<ptrdiff_t>(at), all.end());
		return all[at];
	}
};

struct NodeResult
{
	uint32_t level = 0, triangles = 0, bones = 0, cubes = 0, splitCubes = 0;
	float error = 0.0f;
	bool voxelBranch = false;
	// Over the node's error: from its surface to that of its items.
	float bind = 0.0f, posed = 0.0f, posed95 = 0.0f;          // triangles
	float still95 = 0.0f;                                     // the same nodes drawn without their bones: what the measure says of motion that is lost
	float backBind = 0.0f, backPosed = 0.0f;                  // the 95th percentile from the items to the triangles, which also sees what is missing
	float voxelBind = 0.0f, voxelCube = 0.0f, voxelCell = 0.0f; // the 95th percentile over cells: at rest; posed by their cube's bone; by their own
};

// At most this many points of a node, evenly taken.
constexpr size_t kPoints = 2000;

NodeResult Measure(const ClusterLODMergeNodeView& node, std::span<const Pose> poses)
{
	NodeResult out;
	out.level = node.level;
	out.error = node.error;
	out.voxelBranch = node.voxelBranch;
	out.triangles = static_cast<uint32_t>(node.node.indices.size() / 3u);
	std::set<uint32_t> bones;
	for (const ClusterLODMergeInfluences& of : node.node.influences) {
		for (uint32_t k = 0; k < 8u; ++k) {
			if (of.weights[k] > 0.0f) bones.insert(of.joints[k]);
		}
	}
	struct Cell { XMFLOAT3 center; uint32_t own, cube; };
	std::vector<Cell> cells;
	for (const ClusterLODMergeNodeView::Voxels& voxels : node.voxels) {
		const VoxelGroupPayload& payload = *voxels.payload;
		out.cubes += voxels.cubes;
		std::map<std::array<uint32_t, 3>, std::map<uint32_t, float>> weights;
		for (const VoxelCell& cell : payload.activeCells) weights[{ cell.x / 4u, cell.y / 4u, cell.z / 4u }][cell.dominantBoneIndex] += (std::max)(cell.opacity, 1e-6f);
		for (const auto& [cube, of] : weights) out.splitCubes += static_cast<uint32_t>(of.size());
		for (const VoxelCell& cell : payload.activeCells) {
			auto& of = weights[{ cell.x / 4u, cell.y / 4u, cell.z / 4u }];
			uint32_t strongest = CLOD_VOXEL_STATIC_BONE_INDEX;
			float weight = 0.0f;
			for (const auto& [bone, w] : of) {
				if (bone != CLOD_VOXEL_STATIC_BONE_INDEX && w > weight) {
					strongest = bone;
					weight = w;
				}
			}
			if (cell.dominantBoneIndex != CLOD_VOXEL_STATIC_BONE_INDEX) bones.insert(cell.dominantBoneIndex);
			cells.push_back({ XMFLOAT3(payload.aabbMin.x + (static_cast<float>(cell.x) + 0.5f) * payload.voxelWidth, payload.aabbMin.y + (static_cast<float>(cell.y) + 0.5f) * payload.voxelWidth,
				payload.aabbMin.z + (static_cast<float>(cell.z) + 0.5f) * payload.voxelWidth), cell.dominantBoneIndex, strongest });
		}
	}
	out.bones = static_cast<uint32_t>(bones.size());

	Distances bind, posed, still, backBind, backPosed, voxelBind, voxelCube, voxelCell;
	const auto one = [](uint32_t bone) {
		ClusterLODMergeInfluences of;
		of.joints[0] = bone;
		of.weights[0] = bone != CLOD_VOXEL_STATIC_BONE_INDEX ? 1.0f : 0.0f;
		return of;
	};
	// One pose after another: each holds a posed copy of all the items' triangles, and several nodes are measured at once.
	for (size_t p = 0; p <= poses.size(); ++p) {
		const Pose* const pose = p == 0u ? nullptr : &poses[p - 1u];
		const auto centerOf = [](const Triangle& t) { return XMFLOAT3((t.a.x + t.b.x + t.c.x) / 3.0f, (t.a.y + t.b.y + t.c.y) / 3.0f, (t.a.z + t.b.z + t.c.z) / 3.0f); };
		std::vector<Triangle> posedItems = PosedTriangles(node.items, pose);
		std::vector<XMFLOAT3> from;
		for (size_t t = 0; t < posedItems.size(); t += posedItems.size() / kPoints + 1u) from.push_back(centerOf(posedItems[t]));
		const Surface items(std::move(posedItems));
		const std::vector<Triangle> drawn = PosedTriangles(node.node, pose);
		Distances surface, back, unmoved, byCube, byCell;
		for (size_t t = 0; t < drawn.size(); t += drawn.size() / kPoints + 1u) {
			XMFLOAT3 center;
			XMStoreFloat3(&center, XMVectorScale(XMVectorAdd(XMVectorAdd(XMLoadFloat3(&drawn[t].a), XMLoadFloat3(&drawn[t].b)), XMLoadFloat3(&drawn[t].c)), 1.0f / 3.0f));
			for (const XMFLOAT3& point : { drawn[t].a, center }) surface.Add(items.Distance(point));
		}
		for (size_t c = 0; c < cells.size(); c += cells.size() / kPoints + 1u) {
			const auto cube = one(cells[c].cube), own = one(cells[c].own);
			byCube.Add(items.Distance(Posed(cells[c].center, &cube, pose)));
			if (pose) byCell.Add(items.Distance(Posed(cells[c].center, &own, pose)));
		}
		// With voxels, the triangles stand for some of the items only.
		if (!drawn.empty() && cells.empty()) {
			const Surface nodeSurface(drawn);
			for (const XMFLOAT3& point : from) back.Add(nodeSurface.Distance(point));
			const std::vector<Triangle> rest = pose ? PosedTriangles(node.node, nullptr) : std::vector<Triangle>{};
			for (size_t t = 0; t < rest.size(); t += rest.size() / kPoints + 1u) unmoved.Add(items.Distance(centerOf(rest[t])));
		}
		const auto add = [](Distances& to, const Distances& from) { for (const float d : from.all) to.Add(d); };
		add(pose ? posed : bind, surface);
		add(pose ? voxelCube : voxelBind, byCube);
		add(voxelCell, byCell);
		add(still, unmoved);
		add(pose ? backPosed : backBind, back);
	}
	const float scale = node.error > 0.0f ? 1.0f / node.error : 0.0f;
	out.bind = bind.most * scale;
	out.posed = posed.most * scale;
	out.posed95 = posed.Percentile(0.95) * scale;
	out.still95 = still.Percentile(0.95) * scale;
	out.backBind = backBind.Percentile(0.95) * scale;
	out.backPosed = backPosed.Percentile(0.95) * scale;
	out.voxelBind = voxelBind.Percentile(0.95) * scale;
	out.voxelCube = voxelCube.Percentile(0.95) * scale;
	out.voxelCell = voxelCell.Percentile(0.95) * scale;
	return out;
}

std::vector<ClusterLODMergeJoint> ReadJoints(const SkeletonReference& reference, float unboundedAngle)
{
	std::string error;
	const auto skeleton = SkeletonArtifactCache::Load(reference, &error);
	if (!skeleton) throw std::runtime_error("its skeleton: " + error);
	const bool wind = std::ranges::any_of(skeleton->windSimulationGroupIndices, [](uint32_t group) { return group != UINT32_MAX; });
	std::vector<ClusterLODMergeJoint> joints(skeleton->jointNames.size());
	size_t bounded = 0, roots = 0;
	for (size_t j = 0; j < joints.size(); ++j) {
		ClusterLODMergeJoint& joint = joints[j];
		joint.parent = skeleton->parentIndices[j] < 0 ? UINT32_MAX : static_cast<uint32_t>(skeleton->parentIndices[j]);
		const XMFLOAT4X4& bind = skeleton->bindGlobalMatrices[j];
		joint.pivot = XMFLOAT3(bind._41, bind._42, bind._43);
		if (wind) {
			// A joint without a group has no motion of its own.
			const uint32_t group = skeleton->windSimulationGroupIndices[j];
			joint.maxAngle = group == UINT32_MAX ? 0.0f : kBendAndTorsion * kWindAngles[(std::min)(size_t{ group }, kWindAngles.size() - 1u)];
		} else if (unboundedAngle > 0.0f) {
			joint.maxAngle = unboundedAngle;
		}
		bounded += std::isfinite(joint.maxAngle) ? 1u : 0u;
		roots += joint.parent == UINT32_MAX ? 1u : 0u;
	}
	spdlog::info("Bone merge study: {} joints, {} roots, {} bounded, {}", joints.size(), roots, bounded, wind ? "moved by wind" : "no wind groups");
	return joints;
}

}

int RunBoneMergeStudy(const std::filesystem::path& path, const BoneMergeStudyOptions& options)
{
	try {
		auto opened = CLodCache::OpenMetadataFile(path);
		if (opened.status != CLodCache::OpenMetadataStatus::Ok) throw std::runtime_error("the entry cannot be read");
		std::string error;
		// By its name, which gives all its tables.
		const auto file = CLodCache::OpenPart(opened.data.prebuiltData.cacheSource, &error);
		if (!file) throw std::runtime_error(error);
		const ClusterLODPrebuiltData& data = file->Tables();
		if (data.assemblyInstances.empty() || data.assemblySkeletonArtifact.Empty()) throw std::runtime_error("it is no assembly with a skeleton");
		const std::vector<ClusterLODMergeJoint> joints = ReadJoints(data.assemblySkeletonArtifact, options.unboundedAngle);

		std::vector<ClusterLODAssemblyInstanceSpec> placements;
		for (const ClusterLODAssemblyInstance& portal : data.assemblyInstances) {
			ClusterLODAssemblyInstanceSpec& to = placements.emplace_back();
			to.partIndex = portal.stackDepth;
			to.rootNode = portal.targetNode;
			to.transform = data.assemblyTransforms[portal.transformIndex];
			to.flags = portal.flags & ~CLOD_ASSEMBLY_INSTANCE_FLAG_PART_PORTAL;
			to.materialBase = data.assemblyTransformMaterialBases.empty() ? 0u : data.assemblyTransformMaterialBases[portal.transformIndex];
			if (!data.assemblyBoneRemaps.empty()) {
				const ClusterLODAssemblyBoneRemap& remap = data.assemblyBoneRemaps[portal.transformIndex];
				const auto first = data.assemblyBoneRemapIndices.begin() + remap.remapIndexBase;
				to.boneRemapIndices.assign(first, first + remap.remapIndexCount);
			}
		}

		std::mt19937 random(7u);
		std::vector<Pose> poses;
		const auto angleOf = [&](uint32_t j) { return std::isfinite(joints[j].maxAngle) ? joints[j].maxAngle : 0.25f; };
		std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
		for (int i = 0; i < 3; ++i) {
			poses.push_back(MakePose(joints, [&](uint32_t j) {
				XMFLOAT3 axis;
				XMStoreFloat3(&axis, XMVector3Normalize(XMVectorSet(unit(random), unit(random), unit(random) + 1e-3f, 0.0f)));
				return std::pair{ axis, unit(random) * angleOf(j) };
			}));
		}
		// Wind bends all joints the same way, each with a phase, and turns none about its branch.
		for (int i = 0; i < 2; ++i) {
			const float heading = 1.3f * static_cast<float>(i);
			const XMFLOAT3 axis(std::cos(heading), 0.0f, std::sin(heading));
			poses.push_back(MakePose(joints, [&](uint32_t j) { return std::pair{ axis, angleOf(j) / kBendAndTorsion * (0.6f + 0.4f * unit(random)) }; }));
		}

		std::vector<NodeResult> results;
		double measured = 0.0;
		ClusterLODMergeSettings settings = ClusterLODAssemblySettings();
		settings.materialSlotCount = (std::max)(data.materialSlotCount, 1u);
		settings.nodeBoneLimit = options.nodeBoneLimit;
		settings.joints = joints;
		settings.firstUvSetOnly = true;
		settings.jointErrorShare = options.jointErrorShare;
		settings.entryErrorRadiusFraction = options.entryErrorRadiusFraction;
		settings.onNode = [&](const ClusterLODMergeNodeView& view) {
			const auto start = std::chrono::steady_clock::now();
			results.push_back(Measure(view, poses));
			measured += std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
		};
		ClusterLODMergeStats stats;
		const auto begin = std::chrono::steady_clock::now();
		ClusterLODPrebuildArtifacts built = BuildClusterLODAssembly(data.externalParts, placements, settings, &stats);
		const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count() - measured;
		built.prebuiltData.assemblySkeletonArtifact = data.assemblySkeletonArtifact;
		built.prebuiltData.vertexFlags = data.vertexFlags;

		uint64_t pageBytes = 0;
		for (const auto& page : built.cacheBuildData.meshPageBlobs) pageBytes += page.size();
		size_t skinnedNodes = 0, overflow = 0, coarse = 0;
		for (const ClusterLODNodeSkinningInfo& info : built.prebuiltData.nodeSkinningInfos) {
			skinnedNodes += info.boneCount != 0u ? 1u : 0u;
			overflow += (info.flags & CLOD_NODE_SKINNING_FLAG_OVERFLOW) != 0u ? 1u : 0u;
			coarse += (info.flags & CLOD_NODE_SKINNING_FLAG_COARSE_FALLBACK) != 0u ? 1u : 0u;
		}
		spdlog::info("Bone merge study: share {}: {} placements, {} merged nodes in {} levels ({} with bones, {} with voxels), {} open at every distance, {} joints given up, root {} triangles error {:.4f}; {} pages {:.2f} MiB; {} triangles went in; {:.1f} s",
			options.jointErrorShare, placements.size(), stats.nodes, stats.levels, stats.skinnedNodes, stats.voxelNodes, stats.topPortals, stats.collapsedJoints, stats.rootTriangles, stats.rootError,
			built.cacheBuildData.meshPageBlobs.size(), static_cast<double>(pageBytes) / 1048576.0, stats.inputTriangles, seconds);
		spdlog::info("Bone merge study: traversal nodes {}: {} with a bone list, {} over the limit of {}, {} with coarse bounds as a portal is below", built.prebuiltData.nodes.size(), skinnedNodes, overflow,
			options.nodeBoneLimit, coarse);

		CLodCacheLoader::MeshCacheIdentity identity{ data.cacheSource.sourceIdentifier + std::format("#merged_bones={}_{}_{}", std::lround(options.jointErrorShare * 100.0f), std::lround(options.entryErrorRadiusFraction * 100.0f), options.nodeBoneLimit), data.cacheSource.primPath, data.cacheSource.subsetName, false };
		if (!CLodCacheLoader::SavePrebuiltLocked(identity, built.prebuiltData, built.cacheBuildData.AsPayload())) throw std::runtime_error("the merged assembly could not be saved");

		if (!options.nodes.empty()) {
			std::ofstream csv(options.nodes);
			csv << "branch,level,error,triangles,bones,cubes,split_cubes,bind_max,posed_max,posed_95,still_95,back_bind_95,back_posed_95,voxel_bind_95,voxel_cube_95,voxel_cell_95\n";
			for (const NodeResult& r : results) {
				csv << std::format("{},{},{:.5f},{},{},{},{},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f}\n", r.voxelBranch ? "voxel" : "triangle", r.level, r.error, r.triangles, r.bones, r.cubes, r.splitCubes,
					r.bind, r.posed, r.posed95, r.still95, r.backBind, r.backPosed, r.voxelBind, r.voxelCube, r.voxelCell);
			}
		}
		std::map<std::pair<bool, uint32_t>, std::vector<const NodeResult*>> levels;
		for (const NodeResult& r : results) levels[{ r.voxelBranch, r.level }].push_back(&r);
		for (const auto& [key, of] : levels) {
			const auto mean = [&](auto member) {
				double sum = 0.0;
				for (const NodeResult* r : of) sum += static_cast<double>(r->*member);
				return sum / static_cast<double>(of.size());
			};
			const auto most = [&](auto member) {
				double value = 0.0;
				for (const NodeResult* r : of) value = (std::max)(value, static_cast<double>(r->*member));
				return value;
			};
			spdlog::info("Bone merge study: {} level {}: {} nodes, error {:.4f}, {:.0f} triangles, {:.1f} bones (most {:.0f}); distance to its items over its error: bind {:.2f} (most {:.2f}), posed {:.2f} (most {:.2f}), 95% posed {:.2f}, without bones {:.2f} (most {:.2f}); from its items 95% bind {:.2f}, posed {:.2f} (most {:.2f}); "
				"voxels: {:.0f} cubes, {:.0f} if split by bone; 95% of cells: bind {:.2f}, posed by the cube's bone {:.2f} (most {:.2f}), by their own {:.2f} (most {:.2f})",
				key.first ? "voxel" : "triangle", key.second, of.size(), mean(&NodeResult::error), mean(&NodeResult::triangles), mean(&NodeResult::bones), most(&NodeResult::bones), mean(&NodeResult::bind), most(&NodeResult::bind),
				mean(&NodeResult::posed), most(&NodeResult::posed), mean(&NodeResult::posed95), mean(&NodeResult::still95), most(&NodeResult::still95), mean(&NodeResult::backBind),
				mean(&NodeResult::backPosed), most(&NodeResult::backPosed), mean(&NodeResult::cubes), mean(&NodeResult::splitCubes), mean(&NodeResult::voxelBind), mean(&NodeResult::voxelCube),
				most(&NodeResult::voxelCube), mean(&NodeResult::voxelCell), most(&NodeResult::voxelCell));
		}
		return 0;
	} catch (const std::exception& e) {
		spdlog::error("Bone merge study of '{}': {}", path.string(), e.what());
		return 1;
	}
}
