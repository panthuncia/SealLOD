#include "AssemblyMergeMeasure.h"

#include <algorithm>
#include <array>
#include <bit>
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

// How far a joint turns against its parent at most, by its simulation group: the bend and the torsion of the default wind profile are both
// clamped to the angle (default.wind.json), and act about different axes. kOtherAngle: of a skeleton without wind.
constexpr std::array kWindAngles{ 0.12f, 0.16f, 0.22f, 0.28f };
constexpr float kBendAndTorsion = std::numbers::sqrt2_v<float> + 1.0f;
constexpr float kOtherAngle = 0.25f;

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
	uint32_t level = 0, triangles = 0, bones = 0, cubes = 0;
	float error = 0.0f;
	bool voxelBranch = false;
	// Over the node's error: from its surface to that of its items.
	float bind = 0.0f, posed = 0.0f, posed95 = 0.0f;          // triangles
	float still95 = 0.0f;                                     // the same nodes drawn without their bones: what the measure says of motion that is lost
	float backBind = 0.0f, backPosed = 0.0f;                  // the 95th percentile from the items to the triangles, which also sees what is missing
	float voxelBind = 0.0f, voxelPosed = 0.0f;                // the 95th percentile over cells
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
	struct Cell { XMFLOAT3 center; uint32_t bone; };
	std::vector<Cell> cells;
	for (const ClusterLODMergeNodeView::Voxels& voxels : node.voxels) {
		const VoxelGroupPayload& payload = *voxels.payload;
		out.cubes += voxels.cubes;
		for (const VoxelCell& cell : payload.activeCells) {
			if (cell.dominantBoneIndex != CLOD_VOXEL_STATIC_BONE_INDEX) bones.insert(cell.dominantBoneIndex);
			cells.push_back({ XMFLOAT3(payload.aabbMin.x + (static_cast<float>(cell.x) + 0.5f) * payload.voxelWidth, payload.aabbMin.y + (static_cast<float>(cell.y) + 0.5f) * payload.voxelWidth,
				payload.aabbMin.z + (static_cast<float>(cell.z) + 0.5f) * payload.voxelWidth), cell.dominantBoneIndex });
		}
	}
	out.bones = static_cast<uint32_t>(bones.size());

	Distances bind, posed, still, backBind, backPosed, voxelBind, voxelPosed;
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
		Distances surface, back, unmoved, voxels;
		for (size_t t = 0; t < drawn.size(); t += drawn.size() / kPoints + 1u) {
			XMFLOAT3 center;
			XMStoreFloat3(&center, XMVectorScale(XMVectorAdd(XMVectorAdd(XMLoadFloat3(&drawn[t].a), XMLoadFloat3(&drawn[t].b)), XMLoadFloat3(&drawn[t].c)), 1.0f / 3.0f));
			for (const XMFLOAT3& point : { drawn[t].a, center }) surface.Add(items.Distance(point));
		}
		for (size_t c = 0; c < cells.size(); c += cells.size() / kPoints + 1u) {
			const auto bone = one(cells[c].bone);
			voxels.Add(items.Distance(Posed(cells[c].center, &bone, pose)));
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
		add(pose ? voxelPosed : voxelBind, voxels);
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
	out.voxelPosed = voxelPosed.Percentile(0.95) * scale;
	return out;
}

struct Skeleton
{
	std::vector<ClusterLODMergeJoint> joints;
	std::vector<float> angles; // by joint
};

Skeleton ReadSkeleton(const SkeletonReference& reference)
{
	std::string error;
	const auto artifact = SkeletonArtifactCache::Load(reference, &error);
	if (!artifact) throw std::runtime_error("its skeleton: " + error);
	const bool wind = std::ranges::any_of(artifact->windSimulationGroupIndices, [](uint32_t group) { return group != UINT32_MAX; });
	Skeleton skeleton;
	for (size_t j = 0; j < artifact->jointNames.size(); ++j) {
		ClusterLODMergeJoint& joint = skeleton.joints.emplace_back();
		if (artifact->parentIndices[j] >= 0) joint.parent = static_cast<uint32_t>(artifact->parentIndices[j]);
		const XMFLOAT4X4& bind = artifact->bindGlobalMatrices[j];
		joint.pivot = XMFLOAT3(bind._41, bind._42, bind._43);
		// A joint without a group has no motion of its own.
		const uint32_t group = wind ? artifact->windSimulationGroupIndices[j] : 0u;
		skeleton.angles.push_back(!wind ? kOtherAngle : group == UINT32_MAX ? 0.0f : kBendAndTorsion * kWindAngles[(std::min)(size_t{ group }, kWindAngles.size() - 1u)]);
	}
	return skeleton;
}

}

int MeasureAssemblyMerge(const std::filesystem::path& path, const std::filesystem::path& nodes)
{
	try {
		auto opened = CLodCache::OpenMetadataFile(path);
		if (opened.status != CLodCache::OpenMetadataStatus::Ok) throw std::runtime_error("the entry cannot be read");
		std::string error;
		// By its name, which gives all its tables.
		const auto file = CLodCache::OpenPart(opened.data.prebuiltData.cacheSource, &error);
		if (!file) throw std::runtime_error(error);
		const ClusterLODPrebuiltData& data = file->Tables();
		if (data.assemblyInstances.empty() || data.skeletonSlots.size() != 1u) throw std::runtime_error("it is no assembly with one skeleton");
		const auto [joints, angles] = ReadSkeleton(data.skeletonSlots.front().skeleton);

		std::vector<ClusterLODAssemblyInstanceSpec> placements;
		std::set<std::vector<uint32_t>> seen; // a placement has a portal in each branch
		for (const ClusterLODAssemblyInstance& portal : data.assemblyInstances) {
			ClusterLODAssemblyInstanceSpec to;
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
			std::vector<uint32_t> key{ to.partIndex, to.materialBase };
			const auto words = std::bit_cast<std::array<uint32_t, sizeof(to.transform) / sizeof(uint32_t)>>(to.transform);
			key.insert(key.end(), words.begin(), words.end());
			key.insert(key.end(), to.boneRemapIndices.begin(), to.boneRemapIndices.end());
			if (seen.insert(std::move(key)).second) placements.push_back(std::move(to));
		}

		std::mt19937 random(7u);
		std::vector<Pose> poses;
		std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
		for (int i = 0; i < 3; ++i) {
			poses.push_back(MakePose(joints, [&](uint32_t j) {
				XMFLOAT3 axis;
				XMStoreFloat3(&axis, XMVector3Normalize(XMVectorSet(unit(random), unit(random), unit(random) + 1e-3f, 0.0f)));
				return std::pair{ axis, unit(random) * angles[j] };
			}));
		}
		// Wind bends all joints the same way, each with a phase, and turns none about its branch.
		for (int i = 0; i < 2; ++i) {
			const float heading = 1.3f * static_cast<float>(i);
			const XMFLOAT3 axis(std::cos(heading), 0.0f, std::sin(heading));
			poses.push_back(MakePose(joints, [&](uint32_t j) { return std::pair{ axis, angles[j] / kBendAndTorsion * (0.6f + 0.4f * unit(random)) }; }));
		}

		std::vector<NodeResult> results;
		double measured = 0.0;
		ClusterLODMergeSettings settings = ClusterLODAssemblySettings();
		settings.materialSlotCount = (std::max)(data.materialSlotCount, 1u);
		const std::span<const ClusterLODMergeJoint> skeleton(joints);
		settings.skeletons = { &skeleton, 1u };
		settings.onNode = [&](const ClusterLODMergeNodeView& view) {
			const auto start = std::chrono::steady_clock::now();
			results.push_back(Measure(view, poses));
			measured += std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
		};
		ClusterLODMergeStats stats;
		const auto begin = std::chrono::steady_clock::now();
		const ClusterLODPrebuildArtifacts built = BuildClusterLODAssembly(data.externalParts, placements, settings, &stats);
		const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count() - measured;

		uint64_t pageBytes = 0;
		for (const auto& page : built.cacheBuildData.meshPageBlobs) pageBytes += page.size();
		size_t skinnedNodes = 0, overflow = 0, coarse = 0;
		for (const ClusterLODNodeSkinningInfo& info : built.prebuiltData.nodeSkinningInfos) {
			skinnedNodes += info.boneCount != 0u ? 1u : 0u;
			overflow += (info.flags & CLOD_NODE_SKINNING_FLAG_OVERFLOW) != 0u ? 1u : 0u;
			coarse += (info.flags & CLOD_NODE_SKINNING_FLAG_COARSE_FALLBACK) != 0u ? 1u : 0u;
		}
		spdlog::info("Assembly merge: {} joints, {} placements, {} merged nodes in {} levels ({} with bones, {} with voxels), {} open at every distance, {} groupings split by the pages of a link, root {} triangles error {:.4f}; {} pages {:.2f} MiB; {} triangles went in; {:.1f} s",
			joints.size(), placements.size(), stats.nodes, stats.levels, stats.skinnedNodes, stats.voxelNodes, stats.topPortals, stats.linkSplitNodes, stats.rootTriangles, stats.rootError,
			built.cacheBuildData.meshPageBlobs.size(), static_cast<double>(pageBytes) / 1048576.0, stats.inputTriangles, seconds);
		spdlog::info("Assembly merge: traversal nodes {}: {} with a bone list, {} over the limit of {}, {} with coarse bounds as a portal is below", built.prebuiltData.nodes.size(), skinnedNodes, overflow,
			settings.nodeBoneLimit, coarse);

		if (!nodes.empty()) {
			std::ofstream csv(nodes);
			csv << "branch,level,error,triangles,bones,cubes,bind_max,posed_max,posed_95,still_95,back_bind_95,back_posed_95,voxel_bind_95,voxel_posed_95\n";
			for (const NodeResult& r : results) {
				csv << std::format("{},{},{:.5f},{},{},{},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f}\n", r.voxelBranch ? "voxel" : "triangle", r.level, r.error, r.triangles, r.bones, r.cubes,
					r.bind, r.posed, r.posed95, r.still95, r.backBind, r.backPosed, r.voxelBind, r.voxelPosed);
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
			spdlog::info("Assembly merge: {} level {}: {} nodes, error {:.4f}, {:.0f} triangles, {:.1f} bones (most {:.0f}); distance to its items over its error: bind {:.2f} (most {:.2f}), posed {:.2f} (most {:.2f}), 95% posed {:.2f}, without bones {:.2f} (most {:.2f}); from its items 95% bind {:.2f}, posed {:.2f} (most {:.2f}); "
				"voxels: {:.0f} cubes; 95% of cells: bind {:.2f}, posed {:.2f} (most {:.2f})",
				key.first ? "voxel" : "triangle", key.second, of.size(), mean(&NodeResult::error), mean(&NodeResult::triangles), mean(&NodeResult::bones), most(&NodeResult::bones), mean(&NodeResult::bind), most(&NodeResult::bind),
				mean(&NodeResult::posed), most(&NodeResult::posed), mean(&NodeResult::posed95), mean(&NodeResult::still95), most(&NodeResult::still95), mean(&NodeResult::backBind),
				mean(&NodeResult::backPosed), most(&NodeResult::backPosed), mean(&NodeResult::cubes), mean(&NodeResult::voxelBind), mean(&NodeResult::voxelPosed),
				most(&NodeResult::voxelPosed));
		}
		return 0;
	} catch (const std::exception& e) {
		spdlog::error("Assembly merge of '{}': {}", path.string(), e.what());
		return 1;
	}
}
