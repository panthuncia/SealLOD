// Merge hierarchy invariants (docs/merge_hierarchies.md) on a synthetic field of placed parts:
// - what replaces a node's clusters is one group for each of its children, with a child node's clusters or an item's portal; one for
//   several children where they cannot part (voxels, one surface), and then nodes or items, never both,
// - errors grow toward the root, which never refines away; with a cap, no node is over it and the top is a forest,
// - items whose triangles are exact fold into nodes that keep them, with no portal,
// - at any camera distance every item is drawn exactly once: by its open portal or by one drawn ancestor node,
// - and that also while any pages are out, of the merged mesh or of the parts: the node above stands in,
// - node clusters name material slots inside the palette, and host words an embedded mesh's pages carry survive the merge,
// - with voxel items (forked parts), each branch on its own holds all of the above, and voxel-branch nodes voxelize them,
// - with real parts of several levels (TestEntryLevels): a cut of a part is closed and has the error it says, items of different
//   sizes enter the same part at different levels, and at every error the merged mesh, its portals and what it embeds draw
//   each item exactly once.

#include <BasicRenderer/Assets/Import/ClusterLODMergeHierarchy.h>
#include <BasicRenderer/Assets/Import/CLodCache.h>
#include <BasicRenderer/Assets/ClusterLODShaderTypes.h>
#include <BasicRenderer/Streaming/TaskScheduler.h>
#include <ORGClusterLOD/CLodBuildHost.h>
#include <ORGClusterLOD/CLodPageDecoder.h>
#include <ORGClusterLOD/CLodCacheStore.h>
#include <ORGClusterLOD/CLodMeshAsset.h>
#include <ORGClusterLOD/CLodVertexFormat.h>
#include <ORGClusterLOD/ClusterLODMergedMesh.h>
#include <ORGClusterLOD/ClusterLODUtilities.h>
#include <ORGClusterLOD/CachePaths.h>

#include "../../Plugins/ClusterLOD/tests/Support/PartFileRules.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <numeric>
#include <memory>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <thread>
#include <limits>
#include <random>
#include <optional>
#include <tuple>
#include <utility>
#include <vector>

#include <process.h>

namespace {
int g_failures = 0;

#define CHECK(condition)                                                          \
	do {                                                                          \
		if (!(condition)) {                                                       \
			std::fprintf(stderr, "%s:%d FAILED: %s\n", __FILE__, __LINE__, #condition); \
			++g_failures;                                                         \
		}                                                                         \
	} while (false)

// A unit sphere-ish blob, closed and facing outwards: a subdivided cube, so simplification has something to do.
org::clod::ClusterLODMergeGeometry MakeBlob(uint32_t subdivisions, float error, uint16_t slot)
{
	org::clod::ClusterLODMergeGeometry g;
	const int n = static_cast<int>(subdivisions);
	for (int face = 0; face < 6; ++face) {
		const uint32_t base = static_cast<uint32_t>(g.positions.size());
		for (int y = 0; y <= n; ++y) {
			for (int x = 0; x <= n; ++x) {
				const float u = 2.0f * x / n - 1.0f, v = 2.0f * y / n - 1.0f;
				DirectX::XMFLOAT3 p{};
				switch (face) {
				case 0: p = { 1, u, v }; break;
				case 1: p = { -1, v, u }; break;
				case 2: p = { v, 1, u }; break;
				case 3: p = { u, -1, v }; break;
				case 4: p = { u, v, 1 }; break;
				default: p = { v, u, -1 }; break;
				}
				const float len = std::sqrt(p.x * p.x + p.y * p.y + p.z * p.z);
				p = { p.x / len, p.y / len, p.z / len };
				g.positions.push_back(p);
				g.normals.push_back(p);
				g.uvs.push_back({ 0.5f * (u + 1.0f), 0.5f * (v + 1.0f) });
			}
		}
		for (int y = 0; y < n; ++y) {
			for (int x = 0; x < n; ++x) {
				const uint32_t a = base + y * (n + 1) + x, b = a + 1, c = a + (n + 1), d = c + 1;
				g.indices.insert(g.indices.end(), { a, b, c, b, d, c });
			}
		}
	}
	g.triangleSlots.assign(g.indices.size() / 3u, slot);
	g.error = error;
	return g;
}

float ProjectedError(const org::clod::clodBounds& b, DirectX::XMFLOAT3 camera)
{
	if (b.error >= (std::numeric_limits<float>::max)()) return (std::numeric_limits<float>::max)();
	const float dx = b.center[0] - camera.x, dy = b.center[1] - camera.y, dz = b.center[2] - camera.z;
	const float distance = (std::max)(std::sqrt(dx * dx + dy * dy + dz * dz) - b.radius, 0.1f);
	return b.error / distance;
}

// A branch of a merged mesh as its groups say it is, and the renderer's link rule over it (clodTraversal.hlsli).
struct MergedView {
	const org::clod::ClusterLODPrebuiltData& data;
	uint32_t branch;
	std::vector<std::vector<uint32_t>> owners;          // by group: the groups with clusters that refine into it
	std::vector<std::pair<uint32_t, uint32_t>> portals; // the branch's: group, instance

	MergedView(const org::clod::ClusterLODPrebuiltData& dataIn, uint32_t branchIn) :
		data(dataIn), branch(branchIn), owners(dataIn.groups.size())
	{
		for (uint32_t g = 0; g < data.groups.size(); ++g) {
			if (!InBranch(g)) continue;
			for (uint32_t s = 0; s < data.groups[g].segmentCount; ++s) {
				const int32_t refined = data.segments[data.groups[g].firstSegment + s].refinedGroup;
				if (refined < 0) continue;
				std::vector<uint32_t>& list = owners[static_cast<uint32_t>(refined)];
				if (std::ranges::find(list, g) == list.end()) list.push_back(g);
			}
		}
		for (const auto& portal : org::clod::CLodPartView(data).GroupPortals()) {
			if (InBranch(portal.first)) portals.push_back(portal);
		}
	}
	bool Has(uint32_t group, uint32_t flag) const { return (data.groups[group].flags & flag) != 0u; }
	bool InBranch(uint32_t group) const { return (org::clod::ClusterLODGroupBranches(data.groups[group].flags) & branch) != 0u; }
	bool IsVoxel(uint32_t group) const { return Has(group, org::clod::CLOD_GROUP_FLAG_IS_VOXEL); }
	bool IsLink(uint32_t group) const { return Has(group, org::clod::CLOD_GROUP_FLAG_HAS_PORTALS); }
	// The groups used together are named by the last of them.
	uint32_t Lead(uint32_t group) const
	{
		while (Has(group, org::clod::CLOD_GROUP_FLAG_USED_WITH_NEXT)) ++group;
		return group;
	}
	// The groups with what stands in for a group, by their lead; -1 at the top.
	int32_t StandIn(uint32_t lead) const
	{
		int32_t parent = data.groups[lead].parentGroupId;
		while (parent >= 0 && Has(static_cast<uint32_t>(parent), org::clod::CLOD_GROUP_FLAG_USED_WITH_NEXT)) parent = data.groups[static_cast<uint32_t>(parent)].parentGroupId;
		return parent;
	}
	// A portal's group and what stands in for it, up to the top.
	std::vector<uint32_t> Chain(uint32_t portalGroup) const
	{
		std::vector<uint32_t> out{ portalGroup };
		for (int32_t g = StandIn(portalGroup); g >= 0; g = StandIn(static_cast<uint32_t>(g))) {
			out.push_back(static_cast<uint32_t>(g));
			if (out.size() > data.groups.size()) break; // a cycle: reported as a miscount
		}
		return out;
	}
	// How often an item is drawn: by its portal, and by the clusters of each node above it that come from it (none are left when
	// CLOD_GROUP_FLAG_NO_STAND_IN says so; then this counts where they would be). in: a group's own pages and its coarser group's are
	// in. entered: what a link group's portals enter is in. The two sides are evaluated apart, as the shaders do.
	template <typename Wanted, typename In, typename Entered>
	uint32_t Draws(const std::vector<uint32_t>& chain, const Wanted& wanted, const In& in, const Entered& entered) const
	{
		const auto targets = [&](uint32_t group) { return IsLink(group) ? entered(group) : in(group); };
		uint32_t draws = wanted(chain[0]) && targets(chain[0]) && (chain.size() == 1u || in(chain[1])) ? 1u : 0u;
		for (size_t i = 1; i < chain.size(); ++i) {
			draws += wanted(chain[i]) && in(chain[i]) && !(wanted(chain[i - 1u]) && targets(chain[i - 1u])) ? 1u : 0u;
		}
		return draws;
	}
};

struct Sweep { uint32_t opened = 0, merged = 0; };

// Each item drawn once, under the renderer's rule: from everywhere, with everything in, and with any pages missing.
Sweep SweepDraws(const MergedView& view)
{
	std::vector<std::vector<uint32_t>> chains;
	for (const auto& [group, instance] : view.portals) {
		chains.push_back(view.Chain(group));
		CHECK(chains.back().size() > 1u || view.data.groups[group].bounds.error >= (std::numeric_limits<float>::max)());
	}
	Sweep out;
	uint32_t states = 0, holes = 0, doubles = 0;
	std::mt19937 random(7u);
	std::vector<uint8_t> in(view.data.groups.size()), parts(view.data.groups.size());
	for (uint32_t trial = 0; trial < 60u; ++trial) {
		const uint32_t missing = trial == 0u ? 0u : 2u + trial % 5u * 24u; // of 100
		for (uint32_t g = 0; g < view.data.groups.size(); ++g) {
			const bool top = view.InBranch(g) && view.StandIn(view.Lead(g)) < 0;
			in[g] = top || random() % 100u >= missing ? 1u : 0u;
			parts[g] = top || random() % 100u >= missing ? 1u : 0u;
		}
		// A group that is in has its coarser one in. The top is in, and what a portal at the top enters is not tried without.
		std::vector<uint8_t> closed = in;
		for (uint32_t g = 0; g < view.data.groups.size(); ++g) {
			for (int32_t up = static_cast<int32_t>(g); up >= 0; up = view.data.groups[static_cast<uint32_t>(up)].parentGroupId) closed[g] &= in[static_cast<uint32_t>(up)];
		}
		for (const float threshold : { 1e-5f, 1e-4f, 1e-3f, 3e-3f, 1e-2f, 3e-2f, 0.1f }) {
			for (const float distance : { 5.0f, 40.0f, 200.0f, 1000.0f, 1e5f }) {
				const DirectX::XMFLOAT3 camera{ 30.0f + static_cast<float>(trial), 10.0f, -distance };
				const auto wanted = [&](uint32_t group) { return ProjectedError(view.data.groups[group].bounds, camera) > threshold; };
				for (size_t i = 0; i < view.portals.size(); ++i) {
					(wanted(view.portals[i].first) ? out.opened : out.merged) += 1u;
					const uint32_t draws = view.Draws(chains[i], wanted, [&](uint32_t g) { return closed[g] != 0u; }, [&](uint32_t g) { return parts[g] != 0u; });
					++states;
					holes += draws == 0u ? 1u : 0u;
					doubles += draws > 1u ? 1u : 0u;
				}
			}
		}
	}
	std::fprintf(stdout, "  draws: %u states, %u items undrawn, %u drawn twice\n", states, holes, doubles);
	CHECK(doubles == 0u);
	CHECK(holes == 0u);
	return out;
}

struct Case {
	const char* name;
	uint32_t subdivisions0, subdivisions1;
	float error0, error1;
	float cap;
	bool voxelItems = false; // part 1 forks: its items have a voxel branch
	bool shared = false;     // sharedItemBorders: all children of a node are one member set
};

uint32_t Branches(const org::clod::ClusterLODGroup& group) { return org::clod::ClusterLODGroupBranches(group.flags); }

void TestHierarchy(const Case& test)
{
	std::fprintf(stdout, "case %s\n", test.name);
	const bool capped = std::isfinite(test.cap);
	const bool exact = test.error0 <= 0.0f && test.error1 <= 0.0f;
	std::vector<org::clod::ClusterLODMergeGeometry> geometries;
	geometries.push_back(MakeBlob(test.subdivisions0, test.error0, 0));
	geometries.push_back(MakeBlob(test.subdivisions1, test.error1, 1));
	geometries.push_back(MakeBlob(test.subdivisions1, test.error1 * 1.5f, 1));
	std::vector<org::clod::ClusterLODMergeItem> items;
	constexpr int kSide = 12;
	for (int z = 0; z < kSide; ++z) {
		for (int x = 0; x < kSide; ++x) {
			org::clod::ClusterLODMergeItem item;
			item.geometry = static_cast<uint32_t>((x + z) & 1);
			item.part = item.geometry;
			item.partNode = 7;
			item.partTraversalDepth = 3;
			float scale = 1.0f + 0.5f * ((x * 7 + z * 3) % 4); // a mix of sizes
			// Some large enough to merge beside nodes, not among items.
			if ((test.shared || test.voxelItems) && (x * 5 + z) % 11 == 0) scale *= 5.0f;
			DirectX::XMStoreFloat4x4(&item.partToHierarchy,
				DirectX::XMMatrixScaling(scale, scale, scale) * DirectX::XMMatrixTranslation(x * 6.0f, 0.0f, z * 6.0f));
			item.partLodSphere = { 0, 0, 0, 1.0f };
			item.materialBase = item.geometry; // part 0's slots start at palette 0, part 1's at 1; part 1 uses its slot 1
			if (test.voxelItems && item.geometry == 1u) {
				item.voxelGeometry = 2u; // part 1 again, at the error of its voxels
			}
			items.push_back(item);
		}
	}
	org::clod::ClusterLODMergeSettings settings;
	settings.fanout = 4;
	settings.nodeTriangleBudget = 256;
	settings.materialSlotCount = 3;
	settings.maxNodeError = test.cap;
	settings.sharedItemBorders = test.shared;
	org::clod::ClusterLODMergeStats stats{};
	const org::clod::ClusterLODPrebuildArtifacts built = org::clod::BuildClusterLODMergeHierarchy(geometries, items, settings, &stats);
	const org::clod::ClusterLODPrebuiltData& data = built.prebuiltData;
	std::fprintf(stdout, "  top nodes=%u top portals=%u folded nodes=%u folded items=%u rejected=%u\n", stats.topNodes, stats.topPortals, stats.foldedNodes, stats.foldedItems, stats.rejectedNodes);
	std::fprintf(stdout, "merge hierarchy: items=%u nodes=%u levels=%u input=%llu node=%llu root=%u rootError=%g sloppy=%u groups=%zu nodes=%zu pages=%zu\n",
		stats.items, stats.nodes, stats.levels, static_cast<unsigned long long>(stats.inputTriangles),
		static_cast<unsigned long long>(stats.nodeTriangles), stats.rootTriangles, stats.rootError, stats.sloppyNodes,
		data.groups.size(), data.nodes.size(), built.cacheBuildData.meshPageBlobs.size());

	const size_t portals = items.size() - stats.foldedItems;
	const uint32_t branchCount = test.voxelItems ? 2u : 1u;
	CHECK(stats.levels >= 2u);
	CHECK(data.assemblyInstances.size() == portals * branchCount);
	CHECK(data.assemblyTransforms.size() == portals * branchCount);
	CHECK(data.assemblyTransformMaterialBases.size() == portals * branchCount);
	if (test.voxelItems) {
		std::fprintf(stdout, "  voxel items=%u voxel-branch nodes=%u voxel nodes=%u cubes=%llu voxel-branch node tris=%llu\n", stats.voxelItems,
			stats.voxelBranchNodes, stats.voxelNodes, static_cast<unsigned long long>(stats.voxelCubes),
			static_cast<unsigned long long>(stats.voxelBranchNodeTriangles));
		CHECK(stats.voxelItems == items.size() / 2u);
		CHECK(stats.voxelNodes != 0u && stats.voxelCubes != 0u);
		// Half the items are voxels there, so the voxel branch merges fewer triangles.
		CHECK(stats.voxelBranchNodeTriangles < stats.nodeTriangles);
		uint32_t voxelGroups = 0;
		for (const org::clod::ClusterLODGroup& group : data.groups) {
			CHECK((group.flags & (org::clod::CLOD_GROUP_FLAG_BRANCH_TRIANGLE | org::clod::CLOD_GROUP_FLAG_BRANCH_VOXEL)) != 0u);
			if ((group.flags & org::clod::CLOD_GROUP_FLAG_IS_VOXEL) == 0u) continue;
			++voxelGroups;
			CHECK((group.flags & org::clod::CLOD_GROUP_FLAG_BRANCH_VOXEL) != 0u);
			CHECK((group.flags >> org::clod::CLOD_GROUP_VOXEL_MATERIAL_SLOT_SHIFT) == 2u); // part 1's slot 1 at its palette base 1
			CHECK(group.representationError > 0.0f && group.pageCount != 0u);
		}
		CHECK(voxelGroups >= stats.voxelNodes);
		CHECK(built.prebuiltData.voxelPageCount != 0u);
	}
	for (uint32_t branch = 1u; branch <= (test.voxelItems ? 2u : 1u); ++branch) {
	const uint32_t branchBit = test.voxelItems ? branch : org::clod::CLOD_BRANCH_ALL;
	CHECK(data.materialSlotCount == 3u);
	if (!capped) CHECK(data.maxTraversalDepth >= 3u + 2u);
	if (exact) CHECK(stats.foldedNodes != 0u && stats.foldedItems != 0u);
	else CHECK(stats.foldedItems == 0u);
	if (capped) CHECK(stats.topNodes + stats.topPortals > 1u);
	for (const org::clod::ClusterLODAssemblyInstance& instance : data.assemblyInstances) {
		CHECK((instance.flags & org::clod::CLOD_ASSEMBLY_INSTANCE_FLAG_PART_PORTAL) != 0u);
		CHECK(instance.targetNode == 7u);
		CHECK(instance.stackDepth <= 1u);
	}

	const MergedView view(data, branchBit);
	uint32_t tops = 0, prunedSets = 0;
	const auto sphere = [&](uint32_t g) { const auto& b = data.groups[g].bounds; return DirectX::XMFLOAT4(b.center[0], b.center[1], b.center[2], b.radius); };
	for (uint32_t g = 0; g < data.groups.size(); ++g) {
		const org::clod::ClusterLODGroup& group = data.groups[g];
		if (!view.InBranch(g)) continue;
		CHECK(group.meshletCount <= org::clod::kMergeGroupMaxClusters);
		CHECK((group.pageCount != 0u) == (group.segmentCount != 0u));
		const auto portalCount = std::ranges::count(view.portals, g, &std::pair<uint32_t, uint32_t>::first);
		// Portals or clusters, never both: a group's residency says nothing about other parts.
		CHECK((portalCount != 0) == view.IsLink(g));
		CHECK((portalCount != 0) == (group.segmentCount == 0u));
		if (view.Lead(g) != g) {
			CHECK(!view.IsLink(g) && !view.IsLink(g + 1u) && view.InBranch(g + 1u));
			CHECK(data.groups[g + 1u].parentGroupId == static_cast<int32_t>(g));
			CHECK(std::memcmp(&group.bounds, &data.groups[g + 1u].bounds, sizeof(org::clod::clodBounds)) == 0);
			CHECK(view.owners[g].empty()); // clusters refine into the last
		}
		else {
			const int32_t standIn = view.StandIn(g);
			CHECK((standIn < 0) == (group.bounds.error >= (std::numeric_limits<float>::max)()));
			CHECK(view.Has(g, org::clod::CLOD_GROUP_FLAG_NO_STAND_IN) == (standIn >= 0 && view.owners[g].empty()));
			prunedSets += view.Has(g, org::clod::CLOD_GROUP_FLAG_NO_STAND_IN) ? 1u : 0u;
			if (standIn < 0) {
				++tops;
				// Voxels merge where that is cheaper, so a portal can stay at the top.
				if (view.IsLink(g)) CHECK((capped || branchBit == org::clod::CLOD_BRANCH_VOXEL) && portalCount == 1);
			}
			else {
				const uint32_t parent = static_cast<uint32_t>(standIn);
				CHECK(group.bounds.error <= test.cap && data.groups[parent].bounds.error >= group.bounds.error);
				// Wanted no later than what stands in for it: its sphere is inside.
				const DirectX::XMFLOAT4 own = sphere(g), outer = sphere(parent);
				const float apart = std::sqrt((own.x - outer.x) * (own.x - outer.x) + (own.y - outer.y) * (own.y - outer.y) + (own.z - outer.z) * (own.z - outer.z));
				CHECK(apart + own.w <= outer.w * 1.0001f);
				for (const uint32_t owner : view.owners[g]) CHECK(view.Lead(owner) == parent);
			}
			if (!test.shared && !view.IsVoxel(g) && branchBit != org::clod::CLOD_BRANCH_VOXEL) CHECK(portalCount <= 1); // one member each
		}
		for (uint32_t s = 0; s < group.segmentCount; ++s) {
			if (data.segments[group.firstSegment + s].refinedGroup < 0) CHECK(exact); // a folded node: exact triangles, no children
		}
	}
	if (branchBit != org::clod::CLOD_BRANCH_VOXEL) CHECK(capped ? tops > 1u : tops == 1u);
	else CHECK(tops == stats.voxelBranchTops);
	CHECK(view.portals.size() == portals);
	CHECK(data.portalEntryErrors.size() == data.assemblyInstances.size());
	for (const auto& [group, instance] : view.portals) {
		const uint32_t part = data.assemblyInstances[instance].stackDepth;
		const float entry = part == 1u && test.voxelItems && branch == org::clod::CLOD_BRANCH_VOXEL ? geometries[2].error : geometries[part].error;
		CHECK(data.portalEntryErrors[instance] == entry);
	}

	const Sweep sweep = SweepDraws(view);
	std::fprintf(stdout, "  %u member sets without a stand-in\n", prunedSets);
	CHECK(exact || (sweep.opened != 0u && sweep.merged != 0u)); // the sweep saw both (exact items all fold: nothing opens)
	}
	if (test.shared) CHECK(stats.passThroughNodes != 0u); // sizes are mixed, so sets were too

	// Node clusters name palette slots.
	uint32_t slotsSeen = 0;
	for (const auto& blob : built.cacheBuildData.meshPageBlobs) {
		org::clod::CLodPageHeader header{};
		if (blob.size() < sizeof(header)) continue;
		std::memcpy(&header, blob.data(), sizeof(header));
		if (header.formatAndKind != org::clod::CLOD_TRIANGLE_PAGE_MAGIC) continue;
		CHECK((header.attributeMask & org::clod::CLOD_PAGE_ATTRIBUTE_HOST_WORDS) == 0u); // merge builds take no host hook
		for (uint32_t m = 0; m < header.meshletCount; ++m) {
			org::clod::CLodMeshletDescriptor desc{};
			std::memcpy(&desc, blob.data() + header.descriptorOffset + m * sizeof(desc), sizeof(desc));
			const uint32_t slot = desc.materialSlot;
			CHECK(slot < 3u);
			slotsSeen |= 1u << slot;
		}
	}
	CHECK(slotsSeen == 0x5u); // part 0's slot 0 (base 0) and part 1's slot 1 (base 1) reach the merged geometry
}

void PrintVoxelLevels(const std::vector<org::clod::ClusterLODMergeVoxelLevel>& levels)
{
	for (const org::clod::ClusterLODMergeVoxelLevel& level : levels) {
		if (level.entities != 0u) std::fprintf(stdout, "  width %.4g: %u entities, %u regions, %u traced, %u nodes, %u sets, %llu cubes, %u clusters\n", level.width, level.entities, level.regions, level.traced,
			level.nodes, level.sets, static_cast<unsigned long long>(level.cubes), level.clusters);
	}}

// A field of balls with a voxel branch, side times side of them, whose parts cost `cuts` to draw.
struct VoxelField
{
	std::vector<org::clod::ClusterLODMergeGeometry> geometries;
	std::vector<org::clod::ClusterLODMergeItem> items;
	org::clod::ClusterLODMergeSettings settings;

	VoxelField(int side, float apart, std::vector<org::clod::ClusterLODMergePartCut> cuts)
	{
		geometries.push_back(MakeBlob(8, 0.02f, 0));
		geometries.push_back(MakeBlob(16, 0.004f, 0));
		geometries[1].cuts = std::move(cuts);
		settings.voxelMergeBytes = 64.0f; // the field is about how nodes merge
		for (int i = 0; i < side * side; ++i) {
			org::clod::ClusterLODMergeItem& item = items.emplace_back();
			item.voxelGeometry = 1u;
			item.part = static_cast<uint32_t>(i % side + i / side * 5) % 24u; // near each other, more than a link names
			item.partNode = 7;
			item.partTraversalDepth = 3;
			DirectX::XMStoreFloat4x4(&item.partToHierarchy, DirectX::XMMatrixTranslation(apart * static_cast<float>(i % side), 0.0f, apart * static_cast<float>(i / side)));
			item.partLodSphere = { 0, 0, 0, 1.0f };
		}
	}
	org::clod::ClusterLODPrebuildArtifacts Build(org::clod::ClusterLODMergeStats& stats)
	{
		stats = {};
		return org::clod::BuildClusterLODMergeHierarchy(geometries, items, settings, &stats);
	}
};

// Voxels merge by one rule, whatever the asset: regions as large as their width can stand for, on one lattice, where that is cheaper to draw.
void TestVoxelLevels()
{
	using namespace org::clod;
	std::fprintf(stdout, "case voxel levels\n");
	const std::vector<ClusterLODMergePartCut> costly{ { 0.004f, 12u, 1536u, { 0u, 1u, 2u } }, { 0.05f, 3u, 200u, { 1u } } };
	ClusterLODMergeStats stats;
	VoxelField field(16, 5.0f, costly);
	field.settings.maxNodeError = 2.0f; // a node over all of the field, of a radius of some 54, comes well before that
	std::vector<ClusterLODMergeVoxelLevel> voxelLevels;
	field.settings.voxelLevels = &voxelLevels;
	const ClusterLODPrebuildArtifacts built = field.Build(stats);
	const ClusterLODPrebuiltData& data = built.prebuiltData;
	const MergedView view(data, CLOD_BRANCH_VOXEL);
	(void)SweepDraws(view);

	// By error: the spheres of the nodes there.
	std::map<float, std::set<std::array<float, 4>>> spheres;
	uint32_t tooWide = 0, tooClose = 0, tooMany = 0, offLattice = 0, severalSets = 0, notNested = 0;
	for (uint32_t g = 0; g < data.groups.size(); ++g) {
		const ClusterLODGroup& group = data.groups[g];
		if (!view.InBranch(g) || !view.IsVoxel(g)) continue;
		const float width = group.representationError;
		std::set<int32_t> refined;
		for (uint32_t s = 0; s < group.segmentCount; ++s) refined.insert(data.segments[group.firstSegment + s].refinedGroup);
		severalSets += refined.size() > 1u ? 1u : 0u;
		for (const int32_t child : refined) {
			CHECK(child >= 0);
			if (child < 0) continue;
			// What it refines into has the node's own sphere and error (MakeBounds of the parent).
			const clodBounds& of = data.groups[static_cast<uint32_t>(child)].bounds;
			tooWide += of.radius <= field.settings.voxelRegionRadius * of.error * 1.001f ? 0u : 1u;
			spheres[of.error].insert({ of.center[0], of.center[1], of.center[2], of.radius });
			if (group.bounds.error != (std::numeric_limits<float>::max)()) {
				const float dx = of.center[0] - group.bounds.center[0], dy = of.center[1] - group.bounds.center[1], dz = of.center[2] - group.bounds.center[2];
				notNested += std::sqrt(dx * dx + dy * dy + dz * dz) + of.radius <= group.bounds.radius * 1.001f && of.error < group.bounds.error ? 0u : 1u;
			}
			if (view.IsVoxel(static_cast<uint32_t>(child))) tooClose += width >= data.groups[static_cast<uint32_t>(child)].representationError * field.settings.minNodeDrawWindow ? 0u : 1u;
			std::set<uint32_t> targets; // the child's groups, each at most a page or a run of them
			for (uint32_t c = static_cast<uint32_t>(child);; --c) {
				targets.insert(c);
				if (c == 0u || !view.Has(c - 1u, CLOD_GROUP_FLAG_USED_WITH_NEXT)) break;
			}
			tooMany += view.IsLink(static_cast<uint32_t>(child)) || targets.size() <= CLOD_LINK_MAX_TARGETS ? 0u : 1u;
		}
	}
	for (const std::vector<std::byte>& bytes : built.cacheBuildData.meshPageBlobs) {
		CLodCache::VoxelPage page;
		if (CLodCache::GetPageKind(bytes) != CLodCache::PageKind::Voxel || !CLodCache::VoxelPage::Parse(bytes, page)) continue;
		for (uint32_t c = 0; c < page.ClusterCount(); ++c) {
			const CLodVoxelClusterRecord cluster = page.Cluster(c);
			const float cube = 4.0f * cluster.aabbMinAndVoxelWidth.w;
			for (const float at : { cluster.aabbMinAndVoxelWidth.x, cluster.aabbMinAndVoxelWidth.y, cluster.aabbMinAndVoxelWidth.z }) offLattice += std::fabs(at / cube - std::round(at / cube)) < 1e-3f ? 0u : 1u;
		}
	}
	PrintVoxelLevels(voxelLevels);

	CHECK(tooWide == 0u && tooClose == 0u && tooMany == 0u && offLattice == 0u && notNested == 0u);
	CHECK(severalSets != 0u);
	CHECK(spheres.size() >= 3u && spheres.begin()->second.size() > 1u); // a wide field is regions first
	CHECK(spheres.rbegin()->second.size() < spheres.begin()->second.size());
	CHECK(stats.voxelBranchTops == 1u);
}

// What is already as cheap as a node could be stays, and so does what a node would not make cheap enough.
void TestVoxelMergeCost()
{
	using namespace org::clod;
	std::fprintf(stdout, "case voxel merge cost\n");
	ClusterLODMergeStats stats;
	// Balls too far apart to share a node: nothing merges, because the measure says so.
	VoxelField cheap(6, 400.0f, { { 0.004f, 1u, 12u, { 0u } } });
	cheap.settings.maxNodeError = 0.8f;
	(void)cheap.Build(stats);
	CHECK(stats.voxelNodes == 0u && stats.voxelBranchTopPortals == cheap.items.size());
	// Near each other they are worth a node.
	VoxelField close(6, 2.5f, { { 0.004f, 1u, 12u, { 0u } } });
	close.settings.maxNodeError = 0.8f;
	(void)close.Build(stats);
	CHECK(stats.voxelNodes != 0u && stats.voxelBranchTops == 1u);
	// A node that takes too many bytes for what it saves is not worth it either.
	close.settings.voxelMergeBytes = 0.01f;
	(void)close.Build(stats);
	CHECK(stats.voxelNodes == 0u);
	// Nor one that is hardly cheaper to draw.
	close.settings.voxelMergeBytes = 64.0f;
	close.settings.voxelMergeGain = 1e6f;
	(void)close.Build(stats);
	CHECK(stats.voxelNodes == 0u);
}

// Every third ball is known much worse than the others: it waits for a width that is over its error.
void TestVoxelsWait()
{
	using namespace org::clod;
	std::fprintf(stdout, "case voxels wait\n");
	ClusterLODMergeStats stats;
	VoxelField mixed(16, 2.5f, { { 0.02f, 200u, 25600u, { 0u, 1u, 2u } }, { 0.15f, 3u, 200u, { 1u } } });
	mixed.geometries[1].error = 0.02f;
	mixed.geometries.push_back(mixed.geometries[1]);
	mixed.geometries[2].error = 0.1f;
	mixed.geometries[2].cuts[0].error = 0.1f;
	for (size_t i = 0; i < mixed.items.size(); i += 3u) mixed.items[i].voxelGeometry = 2u;
	mixed.settings.maxNodeError = 2.0f;
	const ClusterLODPrebuildArtifacts waited = mixed.Build(stats);
	const MergedView waitedView(waited.prebuiltData, CLOD_BRANCH_VOXEL);
	(void)SweepDraws(waitedView);
	uint32_t worse = 0, fine = 0, tooFine = 0, enteredTooCoarse = 0, apart = 0;
	for (const auto& [g, instance] : waitedView.portals) {
		const ClusterLODGroup& group = waited.prebuiltData.groups[g];
		if (group.bounds.error == (std::numeric_limits<float>::max)()) continue;
		const ClusterLODAssemblyTransform& t = waited.prebuiltData.assemblyTransforms[waited.prebuiltData.assemblyInstances[instance].transformIndex];
		const auto item = std::ranges::find_if(mixed.items, [&](const ClusterLODMergeItem& i) { return std::abs(i.partToHierarchy._41 - t.row0.w) < 1e-3f && std::abs(i.partToHierarchy._43 - t.row2.w) < 1e-3f; });
		CHECK(item != mixed.items.end());
		if (item == mixed.items.end()) continue;
		worse += item->voxelGeometry == 2u ? 1u : 0u;
		fine += group.bounds.error < 0.1f ? 1u : 0u;
		tooFine += group.bounds.error >= mixed.geometries[item->voxelGeometry].error * mixed.settings.minNodeDrawWindow * 0.999f ? 0u : 1u;
		enteredTooCoarse += waited.prebuiltData.portalEntryErrors[instance] < group.bounds.error ? 0u : 1u;
		// The ball, of radius 1, is in the sphere that decides when its portal opens.
		const float dx = t.row0.w - group.bounds.center[0], dy = group.bounds.center[1], dz = t.row2.w - group.bounds.center[2];
		apart += std::sqrt(dx * dx + dy * dy + dz * dz) + 1.0f <= group.bounds.radius * 1.001f ? 0u : 1u;
	}
	CHECK(worse != 0u && fine != 0u && tooFine == 0u && enteredTooCoarse == 0u && apart == 0u);
}

// Two materials on the same surface, every other triangle: a merged node draws no place twice.
void TestPlacesOnce()
{
	using namespace org::clod;
	std::fprintf(stdout, "case places once\n");
	VoxelField field(5, 1.5f, { { 0.004f, 40u, 4000u, { 0u } } });
	field.settings.voxelRaysPerCell = 12u; // which cells there are is no matter here
	ClusterLODMergeGeometry& ball = field.geometries[1];
	ball.triangleSlots.resize(ball.indices.size() / 3u);
	for (size_t t = 0; t < ball.triangleSlots.size(); ++t) ball.triangleSlots[t] = static_cast<uint16_t>(t / 2u % 2u);
	field.settings.materialSlotCount = 2u;
	field.settings.maxNodeError = 1.0f;
	size_t twice = 0, nodes = 0, cells = 0; // of nodes that draw both
	field.settings.onNode = [&](const ClusterLODMergeNodeView& node) {
		std::set<std::array<int64_t, 4>> places;
		size_t of = 0;
		for (const ClusterLODMergeNodeView::Voxels& voxels : node.voxels) {
			const VoxelGroupPayload& payload = *voxels.payload;
			const auto at = [&](float from, uint32_t cell) { return std::llround(from / payload.voxelWidth) + static_cast<int64_t>(cell); };
			for (const VoxelCell& cell : payload.activeCells) {
				places.insert({ cell.refinedGroup, at(payload.aabbMin.x, cell.x), at(payload.aabbMin.y, cell.y), at(payload.aabbMin.z, cell.z) });
				++of;
			}
		}
		if (node.voxels.size() < 2u) return;
		++nodes;
		cells += of;
		twice += of - places.size();
	};
	ClusterLODMergeStats stats;
	(void)field.Build(stats);
	std::fprintf(stdout, "  %zu nodes, %zu cells, %zu in a place that is drawn already\n", nodes, cells, twice);
	CHECK(nodes != 0u && twice == 0u);
}

// Foliage, whose cells are all seen through: a voxel for three times its width squared of leaves, less where several leaves share one.
void TestThinnedFoliage()
{
	using namespace org::clod;
	std::fprintf(stdout, "case thinned foliage\n");
	VoxelField field(8, 1.5f, { { 0.004f, 40u, 4000u, { 0u } } });
	ClusterLODMergeGeometry& leaves = field.geometries[1];
	leaves = {};
	leaves.error = 0.004f;
	leaves.cuts = { { 0.004f, 40u, 4000u, { 0u } } };
	std::mt19937 random(3u);
	const auto between = [&](float least, float most) { return std::uniform_real_distribution<float>(least, most)(random); };
	for (uint32_t leaf = 0; leaf < 1500u; ++leaf) {
		const DirectX::XMVECTOR at = DirectX::XMVectorSet(between(-0.8f, 0.8f), between(-0.8f, 0.8f), between(-0.8f, 0.8f), 0.0f);
		const DirectX::XMVECTOR normal = DirectX::XMVector3Normalize(DirectX::XMVectorSet(between(-1.0f, 1.0f), between(-1.0f, 1.0f), 0.01f + between(0.0f, 1.0f), 0.0f));
		const DirectX::XMVECTOR along = DirectX::XMVector3Normalize(DirectX::XMVector3Orthogonal(normal)), across = DirectX::XMVector3Cross(normal, along);
		for (uint32_t corner = 0; corner < 3u; ++corner) {
			const float turn = DirectX::XM_2PI * static_cast<float>(corner) / 3.0f;
			DirectX::XMStoreFloat3(&leaves.positions.emplace_back(), DirectX::XMVectorAdd(at, DirectX::XMVectorAdd(DirectX::XMVectorScale(along, 0.01f * std::cos(turn)), DirectX::XMVectorScale(across, 0.01f * std::sin(turn)))));
			DirectX::XMStoreFloat3(&leaves.normals.emplace_back(), normal);
			leaves.uvs.push_back({ 0.0f, 0.0f });
			leaves.indices.push_back(leaf * 3u + corner);
		}
	}
	leaves.triangleSlots.assign(1500u, 0u);
	field.settings.maxNodeError = 0.1f;
	field.settings.voxelMergeBytes = 1e6f;
	field.settings.voxelMergeGain = 1.01f;
	std::map<float, std::pair<size_t, size_t>> seen; // by width: cells and cubes
	field.settings.onNode = [&](const ClusterLODMergeNodeView& node) {
		for (const ClusterLODMergeNodeView::Voxels& voxels : node.voxels) {
			seen[voxels.payload->voxelWidth].first += voxels.payload->activeCells.size();
			seen[voxels.payload->voxelWidth].second += voxels.cubes;
		}
	};
	ClusterLODMergeStats stats;
	(void)field.Build(stats);
	const double area = 1500.0 * 0.01 * 0.01 * 1.2990381 * static_cast<double>(field.items.size());
	uint32_t compared = 0;
	for (const auto& [width, of] : seen) {
		const double due = area / (3.0 * width * width);
		std::fprintf(stdout, "  width %.4g: %zu cells in %zu cubes, %.0f due\n", width, of.first, of.second, due);
		if (of.first < 1000u) continue;
		++compared;
		CHECK(static_cast<double>(of.first) < 1.05 * due && static_cast<double>(of.first) > 0.7 * due);
	}
	CHECK(compared != 0u);
}

// Posts that stand anywhere between the lines of the grid: where one is at least as wide as a voxel, its every row is drawn, though no cell of it hides half of
// what is behind it. None of the nodes may take many cubes more for that.
void TestThinSolids()
{
	using namespace org::clod;
	std::fprintf(stdout, "case thin solids\n");
	constexpr float kHalf = 0.1f, kHeight = 3.0f;
	VoxelField field(8, 1.0f, { { 0.004f, 40u, 4000u, { 0u } } });
	ClusterLODMergeGeometry& post = field.geometries[1];
	post = {};
	post.error = 0.004f;
	post.cuts = { { 0.004f, 40u, 4000u, { 0u } } };
	for (uint32_t side = 0; side < 4u; ++side) {
		const float x = side == 0u ? 1.0f : side == 2u ? -1.0f : 0.0f, z = side == 1u ? 1.0f : side == 3u ? -1.0f : 0.0f;
		const uint32_t base = static_cast<uint32_t>(post.positions.size());
		for (const auto& [along, up] : { std::pair{ -1.0f, 0.0f }, std::pair{ 1.0f, 0.0f }, std::pair{ -1.0f, kHeight }, std::pair{ 1.0f, kHeight } }) {
			post.positions.push_back({ kHalf * (x + along * z), up, kHalf * (z - along * x) });
			post.normals.push_back({ x, 0.0f, z });
			post.uvs.push_back({ 0.0f, 0.0f });
		}
		for (const uint32_t corner : { 0u, 1u, 2u, 1u, 3u, 2u }) post.indices.push_back(base + corner);
	}
	post.triangleSlots.assign(post.indices.size() / 3u, 0u);
	for (size_t i = 0; i < field.items.size(); ++i) {
		DirectX::XMFLOAT4X4& at = field.items[i].partToHierarchy;
		at._41 += std::fmod(0.618034f * static_cast<float>(i), 1.0f) * 0.4f;
		at._43 += std::fmod(0.754878f * static_cast<float>(i), 1.0f) * 0.4f;
		field.items[i].partLodSphere = { 0.0f, 0.5f * kHeight, 0.0f, 0.51f * kHeight };
	}
	field.settings.voxelMergeBytes = 1e6f;
	uint32_t rows = 0, open = 0, rowsOfFaint = 0;
	field.settings.onNode = [&](const ClusterLODMergeNodeView& node) {
		for (const ClusterLODMergeNodeView::Voxels& voxels : node.voxels) {
			const VoxelGroupPayload& payload = *voxels.payload;
			if (payload.voxelWidth > 2.0f * kHalf / 1.5f || payload.voxelWidth < 0.7f * kHalf) continue; // a strip lies in any post of one and a half cells
			for (const ClusterLODMergeItem& item : field.items) {
				std::map<uint32_t, float> drawn; // by row: the fullest cell
				for (const VoxelCell& cell : payload.activeCells) {
					const float x = payload.aabbMin.x + (static_cast<float>(cell.x) + 0.5f) * payload.voxelWidth - item.partToHierarchy._41;
					const float z = payload.aabbMin.z + (static_cast<float>(cell.z) + 0.5f) * payload.voxelWidth - item.partToHierarchy._43;
					if ((std::max)(std::fabs(x), std::fabs(z)) < kHalf + 0.5f * payload.voxelWidth) drawn[cell.y] = (std::max)(drawn[cell.y], cell.opacity);
				}
				if (drawn.empty()) continue; // of another node
				const auto row = [&](float y) { return static_cast<uint32_t>((y - payload.aabbMin.y) / payload.voxelWidth); };
				for (uint32_t y = row(payload.voxelWidth) + 1u; y < row(kHeight - payload.voxelWidth); ++y) {
					++rows;
					const auto found = drawn.find(y);
					open += found == drawn.end() ? 1u : 0u;
					rowsOfFaint += found != drawn.end() && found->second < 0.5f ? 1u : 0u;
				}
			}
		}
	};
	ClusterLODMergeStats stats;
	(void)field.Build(stats);
	std::fprintf(stdout, "  %u rows of posts, %u not drawn, %u drawn by a cell that hides less than half\n", rows, open, rowsOfFaint);
	CHECK(rows > 1000u && rowsOfFaint > rows / 20u && open == 0u);
}

// Palette materials: stored once by content, refused when damaged, written again by a save, and deleted when no merged mesh names them.
// used: the parts of the one merged mesh on disk.
void TestMaterials(const std::vector<org::clod::ClusterLODExternalPart>& used)
{
	using namespace org::clod;
	const auto bytesOf = [](const std::string& text) { const auto bytes = std::as_bytes(std::span(text)); return std::vector<std::byte>(bytes.begin(), bytes.end()); };
	const auto files = [] {
		std::vector<std::filesystem::path> out;
		for (const auto& entry : std::filesystem::directory_iterator(GetCacheRootPath() / "clod" / "materials")) out.push_back(entry.path());
		return out;
	};
	CHECK(used.size() == 2u && used[0].material != 0u && used[1].material != 0u && used[0].material != used[1].material);
	for (const ClusterLODExternalPart& part : used) CHECK(CLodCache::TryLoadMaterial(part.material) == bytesOf(part.assetKey));
	CHECK(CLodCache::SaveMaterial({}) == uint64_t{ 0 });
	CHECK(CLodCache::TryLoadMaterial(0u).empty() && CLodCache::TryLoadMaterial(used[0].material ^ 1u).empty());

	const std::vector<std::byte> other = bytesOf("a material no merged mesh names");
	const uint64_t name = CLodCache::SaveMaterial(other).value_or(0u);
	CHECK(name != 0u && CLodCache::SaveMaterial(other) == name && files().size() == 3u);
	for (const auto& file : files()) {
		if (file.stem() != std::format("{:016x}", name)) continue;
		std::fstream(file, std::ios::binary | std::ios::in | std::ios::out).put('A');
		CHECK(CLodCache::TryLoadMaterial(name).empty());
		std::filesystem::resize_file(file, 5u);
		CHECK(CLodCache::TryLoadMaterial(name).empty());
	}
	CHECK(CLodCache::SaveMaterial(other) == name && CLodCache::TryLoadMaterial(name) == other);

	CHECK(CLodCache::RemoveUnusedMaterials() == 1u && files().size() == 2u);
	CHECK(CLodCache::TryLoadMaterial(name).empty());
	for (const ClusterLODExternalPart& part : used) CHECK(!CLodCache::TryLoadMaterial(part.material).empty());
}

// A merged mesh's references survive its cache: the external parts and palette are in its metadata, it can be listed
// by key prefix, and removing it removes it. The builder rejects a palette that does not match the clusters' slots.
void TestMergedMeshCache()
{
	std::fprintf(stdout, "case merged mesh cache\n");
	std::vector<org::clod::ClusterLODMergeGeometry> geometries{ MakeBlob(4, 0.02f, 0), MakeBlob(3, 0.03f, 1) };
	std::vector<org::clod::ClusterLODMergeItem> items;
	for (int i = 0; i < 6; ++i) {
		org::clod::ClusterLODMergeItem item;
		item.geometry = static_cast<uint32_t>(i & 1);
		item.part = item.geometry;
		item.partNode = 0;
		DirectX::XMStoreFloat4x4(&item.partToHierarchy, DirectX::XMMatrixTranslation(i * 3.0f, 0.0f, 0.0f));
		item.partLodSphere = { 0, 0, 0, 1.0f };
		item.materialBase = item.geometry;
		items.push_back(item);
	}
	org::clod::ClusterLODMergeSettings settings;
	settings.fanout = 4;
	settings.nodeTriangleBudget = 128;
	settings.materialSlotCount = 3;
	for (uint32_t p = 0; p < 2; ++p) {
		org::clod::ClusterLODExternalPart part;
		part.sourceIdentifier = "part_source_" + std::to_string(p);
		part.primPath = "/mesh";
		part.buildConfigHash = 0x1234u + p;
		part.assetKey = "meshes/part" + std::to_string(p) + ".nif";
		part.variantHash = p == 1u ? 0xABCDu : 0u;
		if (p == 1u) part.variant = { std::byte{ 1 }, std::byte{ 2 }, std::byte{ 3 } };
		part.partIndex = p;
		part.meshIndex = 2u * p;
		part.nodeCount = 9u + p;
		part.material = org::clod::CLodCache::SaveMaterial(std::as_bytes(std::span(part.assetKey))).value_or(0u);
		settings.externalParts.push_back(part);
	}
	settings.paletteParts = { 0u, 1u, 1u };

	org::clod::ClusterLODMergeSettings badPalette = settings;
	badPalette.paletteParts = { 0u, 1u };
	bool threw = false;
	try {
		(void)org::clod::BuildClusterLODMergeHierarchy(geometries, items, badPalette);
	} catch (const std::exception&) {
		threw = true;
	}
	CHECK(threw);

	const org::clod::ClusterLODPrebuildArtifacts built = org::clod::BuildClusterLODMergeHierarchy(geometries, items, settings);
	CHECK(built.prebuiltData.externalParts == settings.externalParts);
	const std::string key = "test-merged:world_r00001";
	CHECK(org::clod::CLodCache::SaveMergedMesh(key, built.prebuiltData, built.cacheBuildData.AsPayload()));
	CHECK(org::clod::CLodCache::SaveMergedMesh(key, built.prebuiltData, built.cacheBuildData.AsPayload())); // replaces
	const auto loaded = org::clod::CLodCache::TryLoadMergedMesh(key);
	CHECK(loaded.has_value());
	if (loaded) {
		CHECK(loaded->prebuiltData.externalParts == settings.externalParts);
		CHECK(loaded->prebuiltData.paletteParts == settings.paletteParts);
		CHECK(loaded->prebuiltData.materialSlotCount == 3u);
		CHECK(loaded->prebuiltData.assemblyInstances.size() == built.prebuiltData.assemblyInstances.size());
	}
	TestMaterials(settings.externalParts);
	const auto listed = org::clod::CLodCache::ListMergedMeshes("test-merged:");
	CHECK(listed.size() == 1u && listed.front() == key);
	CHECK(org::clod::CLodCache::ListMergedMeshes("other-prefix:").empty());

	// While someone holds the metadata without sharing deletion, a replacement fails and leaves the old entry whole.
	const std::filesystem::path metadata = org::clod::GetCacheRootPath() /
		org::clod::CLodCache::RelativeMetadataPath(org::clod::CLodCache::MergedMeshCacheKey(key), org::clod::CLodCache::MergedMeshBuildConfigHash(key));
	std::filesystem::path pages = metadata;
	pages.replace_extension(".clodbin");
	CHECK(std::filesystem::exists(metadata) && std::filesystem::exists(pages));
	{
		const std::ifstream held(metadata, std::ios::binary);
		CHECK(held.is_open());
#ifdef _WIN32
		CHECK(!org::clod::CLodCache::SaveMergedMesh(key, built.prebuiltData, built.cacheBuildData.AsPayload()));
#endif
		CHECK(std::filesystem::exists(metadata) && std::filesystem::exists(pages));
	}
	CHECK(org::clod::CLodCache::TryLoadMergedMesh(key).has_value());

	// Worlds merge in parallel: listing one world's merged meshes must not stop another from replacing its own.
	{
		std::atomic<bool> stop{ false };
		std::vector<std::thread> listers;
		for (int t = 0; t < 4; ++t) {
			listers.emplace_back([&] { while (!stop.load()) (void)org::clod::CLodCache::ListMergedMeshes("other-prefix:"); });
		}
		int refused = 0;
		for (int i = 0; i < 200; ++i) {
			if (!org::clod::CLodCache::SaveMergedMesh(key, built.prebuiltData, built.cacheBuildData.AsPayload())) ++refused;
		}
		stop = true;
		for (auto& lister : listers) lister.join();
		CHECK(refused == 0);
		CHECK(std::filesystem::exists(metadata) && std::filesystem::exists(pages));
	}

	CHECK(org::clod::CLodCache::RemoveMergedMesh(key));
	CHECK(!std::filesystem::exists(metadata) && !std::filesystem::exists(pages));
	CHECK(!org::clod::CLodCache::TryLoadMergedMesh(key).has_value());
	CHECK(org::clod::CLodCache::ListMergedMeshes("test-merged:").empty());
}

org::clod::ClusterLODExternalPart TestPart(uint32_t p)
{
	org::clod::ClusterLODExternalPart part;
	part.sourceIdentifier = "part_source_" + std::to_string(p);
	part.primPath = "/mesh";
	part.buildConfigHash = 0x1234u + p;
	part.assetKey = "meshes/part" + std::to_string(p) + ".nif";
	part.partIndex = p;
	part.nodeCount = 9u + p;
	return part;
}

// A capped, forked field of the two test parts, as a merged mesh: it has top portals and voxel-branch groups.
org::clod::ClusterLODPrebuildArtifacts BuildFieldMesh(const std::vector<org::clod::ClusterLODMergeGeometry>& geometries, float offset)
{
	std::vector<org::clod::ClusterLODMergeItem> items;
	for (int z = 0; z < 5; ++z) {
		for (int x = 0; x < 5; ++x) {
			org::clod::ClusterLODMergeItem item;
			item.geometry = static_cast<uint32_t>((x + z) & 1);
			item.part = item.geometry;
			item.partNode = 7;
			item.partTraversalDepth = 3;
			const float scale = 1.0f + 0.5f * ((x * 7 + z * 3) % 4);
			DirectX::XMStoreFloat4x4(&item.partToHierarchy,
				DirectX::XMMatrixScaling(scale, scale, scale) * DirectX::XMMatrixTranslation(offset + x * 6.0f, 0.0f, z * 6.0f));
			item.partLodSphere = { 0, 0, 0, 1.0f };
			item.materialBase = item.geometry;
			if (item.geometry == 1u) {
				item.voxelGeometry = 2u;
			}
			items.push_back(item);
		}
	}
	org::clod::ClusterLODMergeSettings settings;
	settings.fanout = 4;
	settings.nodeTriangleBudget = 256;
	settings.materialSlotCount = 3;
	settings.maxNodeError = 1.0f;
	settings.externalParts = { TestPart(0), TestPart(1) };
	settings.paletteParts = { 0u, 1u, 1u };
	return org::clod::BuildClusterLODMergeHierarchy(geometries, items, settings);
}

bool Near(const DirectX::XMFLOAT4& a, const DirectX::XMFLOAT4& b)
{
	return std::abs(a.x - b.x) < 1e-4f && std::abs(a.y - b.y) < 1e-4f && std::abs(a.z - b.z) < 1e-4f && std::abs(a.w - b.w) < 1e-3f;
}

// Every group a page's clusters refine into is one of the mesh's.
void CheckPagesRefineInside(const org::clod::ClusterLODPrebuildArtifacts& built)
{
	const auto groupCount = static_cast<int32_t>(built.prebuiltData.groups.size());
	for (const auto& blob : built.cacheBuildData.meshPageBlobs) {
		uint32_t magic = 0;
		std::memcpy(&magic, blob.data(), sizeof(magic));
		if (magic == org::clod::CLOD_TRIANGLE_PAGE_MAGIC) {
			org::clod::CLodPageHeader header{};
			std::memcpy(&header, blob.data(), sizeof(header));
			for (uint32_t m = 0; m < header.meshletCount; ++m) {
				org::clod::CLodMeshletDescriptor desc{};
				std::memcpy(&desc, blob.data() + header.descriptorOffset + m * sizeof(desc), sizeof(desc));
				CHECK(org::clod::CLodDescRefinedGroupId(desc) < groupCount);
			}
		} else if (magic == org::clod::CLOD_VOXEL_PAGE_MAGIC) {
			org::clod::CLodVoxelPageHeader header{};
			std::memcpy(&header, blob.data(), sizeof(header));
			for (uint32_t c = 0; c < header.clusterCount; ++c) {
				org::clod::CLodVoxelClusterRecord record{};
				std::memcpy(&record, blob.data() + header.descriptorOffset + c * header.clusterRecordStride, sizeof(record));
				CHECK(record.refinedGroup < groupCount);
			}
		}
	}
}

// The host word AddHostWords gives a cluster: a function of its descriptor, which embedding and repacking keep apart from
// its offsets and refined group.
uint32_t TestHostWord(const org::clod::CLodMeshletDescriptor& desc)
{
	return std::bit_cast<uint32_t>(desc.bounds.w) ^ 0xA5A5A5A5u;
}

// A triangle page as a build with a host hook would have made it (CLOD_PAGE_ATTRIBUTE_HOST_WORDS): the host-word array after the
// core descriptors, and every later page offset moved past it.
std::vector<std::byte> AddHostWords(const std::vector<std::byte>& page)
{
	uint32_t magic = 0;
	std::memcpy(&magic, page.data(), sizeof(magic));
	if (magic != org::clod::CLOD_TRIANGLE_PAGE_MAGIC) return page;
	org::clod::CLodPageHeader header{};
	std::memcpy(&header, page.data(), sizeof(header));
	CHECK((header.attributeMask & org::clod::CLOD_PAGE_ATTRIBUTE_HOST_WORDS) == 0u);
	const uint32_t at = header.descriptorOffset + header.meshletCount * static_cast<uint32_t>(sizeof(org::clod::CLodMeshletDescriptor));
	const uint32_t shift = (header.meshletCount * 4u + 3u) & ~3u;
	std::vector<uint32_t> words(header.meshletCount);
	for (uint32_t m = 0; m < header.meshletCount; ++m) {
		org::clod::CLodMeshletDescriptor desc{};
		std::memcpy(&desc, page.data() + header.descriptorOffset + m * sizeof(desc), sizeof(desc));
		words[m] = TestHostWord(desc);
	}
	for (uint32_t* offset : { &header.attributeDescriptorOffset, &header.positionArrayOffset, &header.normalArrayOffset, &header.colorArrayOffset,
			 &header.jointArrayOffset, &header.weightArrayOffset, &header.attributeBitstreamDirectoryOffset, &header.triangleStreamOffset,
			 &header.tangentFrameArrayOffset, &header.boneIndexStreamOffset }) {
		if (*offset != 0u) *offset += shift;
	}
	header.attributeMask |= org::clod::CLOD_PAGE_ATTRIBUTE_HOST_WORDS;
	std::vector<std::byte> out = page;
	out.insert(out.begin() + static_cast<std::ptrdiff_t>(at), shift, std::byte{ 0 });
	std::memcpy(out.data(), &header, sizeof(header));
	std::memcpy(out.data() + at, words.data(), words.size() * sizeof(uint32_t));
	// The UV bitstream directory and the UV descriptors' appearance block offsets are page offsets too.
	for (uint32_t set = 0; header.attributeBitstreamDirectoryOffset != 0u && set < header.attributeSetCount; ++set) {
		uint32_t entry = 0;
		std::memcpy(&entry, out.data() + header.attributeBitstreamDirectoryOffset + set * 4u, sizeof(entry));
		entry += shift;
		std::memcpy(out.data() + header.attributeBitstreamDirectoryOffset + set * 4u, &entry, sizeof(entry));
	}
	for (uint32_t d = 0; header.attributeDescriptorOffset != 0u && d < header.meshletCount * header.attributeSetCount; ++d) {
		org::clod::CLodMeshletAttributeDescriptor uv{};
		std::memcpy(&uv, out.data() + header.attributeDescriptorOffset + d * sizeof(uv), sizeof(uv));
		if (uv.uvRemapOffset != 0u) uv.uvRemapOffset += shift;
		if (uv.normalSpreadOffset != 0u) uv.normalSpreadOffset += shift;
		std::memcpy(out.data() + header.attributeDescriptorOffset + d * sizeof(uv), &uv, sizeof(uv));
	}
	return out;
}

struct PageWordCounts {
	uint32_t clusters = 0;
	uint64_t slotSum = 0;
	uint32_t pagesWithHostWords = 0;
	uint32_t clustersInHostWordPages = 0;
	uint32_t matchingHostWords = 0; // clusters whose host word is TestHostWord of their descriptor
	uint32_t zeroHostWords = 0;
};

PageWordCounts CountPageWords(const std::vector<std::vector<std::byte>>& pages)
{
	PageWordCounts counts;
	for (const auto& blob : pages) {
		uint32_t magic = 0;
		std::memcpy(&magic, blob.data(), sizeof(magic));
		if (magic != org::clod::CLOD_TRIANGLE_PAGE_MAGIC) continue;
		org::clod::CLodPageHeader header{};
		std::memcpy(&header, blob.data(), sizeof(header));
		const bool hostWords = (header.attributeMask & org::clod::CLOD_PAGE_ATTRIBUTE_HOST_WORDS) != 0u;
		counts.pagesWithHostWords += hostWords ? 1u : 0u;
		for (uint32_t m = 0; m < header.meshletCount; ++m) {
			org::clod::CLodMeshletDescriptor desc{};
			std::memcpy(&desc, blob.data() + header.descriptorOffset + m * sizeof(desc), sizeof(desc));
			++counts.clusters;
			counts.slotSum += desc.materialSlot;
			if (!hostWords) continue;
			++counts.clustersInHostWordPages;
			uint32_t word = 0;
			std::memcpy(&word, blob.data() + org::clod::CLodPageHostWordOffset(header.descriptorOffset, header.meshletCount, m), sizeof(word));
			counts.matchingHostWords += word == TestHostWord(desc) ? 1u : 0u;
			counts.zeroHostWords += word == 0u ? 1u : 0u;
		}
	}
	return counts;
}

// Nesting: merged meshes embedded in a bigger one keep their groups (both branches), and their portals open the leaf
// parts, renamed into the root's table, under transforms composed with the item's and material bases past the
// palette block their palette landed in. A root that embeds them can itself be embedded.
void TestEmbedding()
{
	std::fprintf(stdout, "case embedding\n");
	std::vector<org::clod::ClusterLODMergeGeometry> partGeometries{ MakeBlob(8, 0.02f, 0), MakeBlob(6, 0.03f, 1), MakeBlob(6, 0.045f, 1) };
	const org::clod::ClusterLODPrebuildArtifacts m1 = BuildFieldMesh(partGeometries, 0.0f);
	const org::clod::ClusterLODPrebuildArtifacts m2 = BuildFieldMesh(partGeometries, 40.0f);
	std::vector<org::clod::ClusterLODMergeEmbeddedMesh> embedded(2);
	embedded[0] = { m1.prebuiltData, m1.cacheBuildData.meshPageBlobs };
	embedded[1] = { m2.prebuiltData, m2.cacheBuildData.meshPageBlobs };
	// A mesh names a material only at the part that its palette slot names: the root must find it whichever copy has it.
	org::clod::ClusterLODExternalPart shared[2] = { TestPart(0), TestPart(1) };
	embedded[0].data.externalParts[1].material = shared[1].material = 0xBu;
	embedded[1].data.externalParts[0].material = shared[0].material = 0xAu;
	const auto voxelGroups = [](const org::clod::ClusterLODPrebuiltData& d) {
		return std::count_if(d.groups.begin(), d.groups.end(), [](const org::clod::ClusterLODGroup& g) { return (g.flags & org::clod::CLOD_GROUP_FLAG_BRANCH_VOXEL) != 0u; });
	};
	CHECK(voxelGroups(m1.prebuiltData) != 0);

	// The embedded meshes' coarsest stand-ins (a merge only needs triangles in their space, and their error), and a leaf.
	std::vector<org::clod::ClusterLODMergeGeometry> geometries{ MakeBlob(6, 1.5f, 1), MakeBlob(8, 0.02f, 0) };
	DirectX::XMMATRIX placement[3] = {
		DirectX::XMMatrixTranslation(0.0f, 0.0f, 0.0f),
		DirectX::XMMatrixScaling(2.0f, 2.0f, 2.0f) * DirectX::XMMatrixRotationY(0.5f) * DirectX::XMMatrixTranslation(100.0f, 0.0f, 10.0f),
		DirectX::XMMatrixTranslation(60.0f, 0.0f, -20.0f) };
	std::vector<org::clod::ClusterLODMergeItem> items(3);
	for (uint32_t i = 0; i < 3; ++i) {
		org::clod::ClusterLODMergeItem& item = items[i];
		DirectX::XMStoreFloat4x4(&item.partToHierarchy, placement[i]);
		item.partLodSphere = { 0, 0, 0, 1.0f };
		if (i < 2) {
			item.geometry = 0;
			item.embeddedMesh = i;
			item.partTraversalDepth = (i == 0 ? m1 : m2).prebuiltData.maxTraversalDepth;
		} else {
			item.geometry = 1;
			item.part = 0;
			item.partNode = 7;
			item.materialBase = 0;
		}
	}
	org::clod::ClusterLODMergeSettings settings;
	settings.fanout = 4;
	settings.nodeTriangleBudget = 256;
	settings.materialSlotCount = 1;
	settings.externalParts = { TestPart(0) };
	settings.paletteParts = { 0u };
	settings.embeddedMeshes = embedded;
	org::clod::ClusterLODMergeStats stats{};
	const org::clod::ClusterLODPrebuildArtifacts built = org::clod::BuildClusterLODMergeHierarchy(geometries, items, settings, &stats);
	const org::clod::ClusterLODPrebuiltData& data = built.prebuiltData;
	std::fprintf(stdout, "  embedded items=%u groups=%u, root groups=%zu nodes=%zu instances=%zu parts=%zu slots=%u\n", stats.embeddedItems,
		stats.embeddedGroups, data.groups.size(), data.nodes.size(), data.assemblyInstances.size(), data.externalParts.size(), data.materialSlotCount);

	CHECK(stats.embeddedItems == 2u);
	CHECK(stats.embeddedGroups == m1.prebuiltData.groups.size() + m2.prebuiltData.groups.size());
	// Part 0 is shared by the leaf and both embedded meshes: one row each.
	CHECK(data.externalParts.size() == 2u && data.externalParts[0] == shared[0] && data.externalParts[1] == shared[1]);
	// The leaf's palette, then each embedded mesh's, whole.
	CHECK(data.materialSlotCount == 7u);
	CHECK((data.paletteParts == std::vector<uint32_t>{ 0u, 0u, 1u, 1u, 0u, 1u, 1u }));
	CHECK(voxelGroups(data) == voxelGroups(m1.prebuiltData) + voxelGroups(m2.prebuiltData));

	// Transforms: the root's own (one per portal), then each copy's, composed with its item's.
	const size_t copied = m1.prebuiltData.assemblyTransforms.size() + m2.prebuiltData.assemblyTransforms.size();
	CHECK(data.assemblyTransforms.size() > copied);
	const size_t own = data.assemblyTransforms.size() - copied;
	for (uint32_t k = 0; k < 2; ++k) {
		const org::clod::ClusterLODPrebuiltData& source = (k == 0 ? m1 : m2).prebuiltData;
		const size_t base = own + (k == 0 ? 0u : m1.prebuiltData.assemblyTransforms.size());
		const uint32_t paletteBase = k == 0 ? 1u : 4u;
		for (size_t t = 0; t < source.assemblyTransforms.size(); ++t) {
			// Row-vector: part -> embedded mesh -> root.
			const org::clod::ClusterLODAssemblyTransform& s = source.assemblyTransforms[t];
			const DirectX::XMMATRIX sm = DirectX::XMMatrixSet(s.row0.x, s.row1.x, s.row2.x, 0, s.row0.y, s.row1.y, s.row2.y, 0,
				s.row0.z, s.row1.z, s.row2.z, 0, s.row0.w, s.row1.w, s.row2.w, 1);
			DirectX::XMFLOAT4X4 expected;
			DirectX::XMStoreFloat4x4(&expected, sm * placement[k]);
			const org::clod::ClusterLODAssemblyTransform& c = data.assemblyTransforms[base + t];
			CHECK(Near(c.row0, { expected._11, expected._21, expected._31, expected._41 }));
			CHECK(Near(c.row1, { expected._12, expected._22, expected._32, expected._42 }));
			CHECK(Near(c.row2, { expected._13, expected._23, expected._33, expected._43 }));
			CHECK(data.assemblyTransformMaterialBases[base + t] == paletteBase + source.assemblyTransformMaterialBases[t]);
		}
	}

	// Instances: portals open leaf parts; the two into the copies target their roots, inside the root.
	uint32_t intoCopies = 0;
	for (const org::clod::ClusterLODAssemblyInstance& instance : data.assemblyInstances) {
		if ((instance.flags & org::clod::CLOD_ASSEMBLY_INSTANCE_FLAG_PART_PORTAL) != 0u) {
			CHECK(instance.stackDepth < data.externalParts.size());
			CHECK(instance.targetNode == 7u);
		} else {
			++intoCopies;
			CHECK(instance.targetNode < data.nodes.size());
		}
	}
	CHECK(intoCopies == 2u);
	for (const org::clod::ClusterLODNode& node : data.nodes) {
		if (node.range.kind == org::clod::CLOD_NODE_INTERNAL) {
			CHECK(node.range.indexOrOffset + node.range.countMinusOne < data.nodes.size());
			continue;
		}
		CHECK(node.range.ownerGroupId < data.groups.size());
		if (node.range.kind == org::clod::CLOD_NODE_PORTAL) CHECK(node.range.indexOrOffset < data.assemblyInstances.size());
		if (node.range.kind == org::clod::CLOD_NODE_SEGMENT_LEAF) CHECK(node.range.indexOrOffset < data.segments.size());
	}
	for (const org::clod::ClusterLODGroup& group : data.groups) {
		CHECK(group.parentGroupId < static_cast<int32_t>(data.groups.size()));
		CHECK(group.branchGroupId < static_cast<int32_t>(data.groups.size()));
		for (uint32_t s = 0; s < group.segmentCount; ++s) {
			CHECK(data.segments[group.firstSegment + s].refinedGroup < static_cast<int32_t>(data.groups.size()));
		}
	}
	CheckPagesRefineInside(built);

	// Material slots with and without host words. Without a hook anywhere, no page has the array. With one embedded mesh's
	// pages carrying host words (as a hooked build makes them), the root's pages carry each of its clusters' word through
	// the copy and the repacking, every other cluster of such a page stores 0, and the slots are what they were.
	{
		const PageWordCounts plain = CountPageWords(built.cacheBuildData.meshPageBlobs);
		CHECK(plain.pagesWithHostWords == 0u && plain.clusters != 0u);
		std::vector<org::clod::ClusterLODMergeEmbeddedMesh> hooked = embedded;
		for (auto& page : hooked[0].meshPageBlobs) page = AddHostWords(page);
		const PageWordCounts source = CountPageWords(hooked[0].meshPageBlobs);
		CHECK(source.clusters != 0u && source.matchingHostWords == source.clusters);
		org::clod::ClusterLODMergeSettings hookedSettings = settings;
		hookedSettings.embeddedMeshes = hooked;
		const org::clod::ClusterLODPrebuildArtifacts withWords = org::clod::BuildClusterLODMergeHierarchy(geometries, items, hookedSettings);
		const PageWordCounts words = CountPageWords(withWords.cacheBuildData.meshPageBlobs);
		CHECK(words.clusters == plain.clusters && words.slotSum == plain.slotSum);
		CHECK(words.pagesWithHostWords != 0u);
		CHECK(words.matchingHostWords == source.clusters);
		CHECK(words.matchingHostWords + words.zeroHostWords == words.clustersInHostWordPages);
		CheckPagesRefineInside(withWords);
	}

	// The root's cache round-trips with the merged tables.
	const std::string key = "test-merged:world_nested";
	CHECK(org::clod::CLodCache::SaveMergedMesh(key, data, built.cacheBuildData.AsPayload()));
	const auto loaded = org::clod::CLodCache::TryLoadMergedMesh(key);
	CHECK(loaded.has_value());
	if (loaded) {
		CHECK(loaded->prebuiltData.externalParts == data.externalParts);
		CHECK(loaded->prebuiltData.paletteParts == data.paletteParts);
		CHECK(loaded->prebuiltData.groups.size() == data.groups.size());
	}
	org::clod::CLodCache::RemoveMergedMesh(key);

	// One more level: the nested root, embedded beside one of the meshes it embeds.
	std::vector<org::clod::ClusterLODMergeEmbeddedMesh> outer(2);
	outer[0] = { data, built.cacheBuildData.meshPageBlobs };
	outer[1] = { m1.prebuiltData, m1.cacheBuildData.meshPageBlobs };
	std::vector<org::clod::ClusterLODMergeItem> outerItems(2);
	for (uint32_t i = 0; i < 2; ++i) {
		outerItems[i].geometry = 0;
		outerItems[i].embeddedMesh = i;
		outerItems[i].partLodSphere = { 0, 0, 0, 1.0f };
		DirectX::XMStoreFloat4x4(&outerItems[i].partToHierarchy, DirectX::XMMatrixTranslation(i * 300.0f, 0.0f, 0.0f));
	}
	org::clod::ClusterLODMergeSettings outerSettings;
	outerSettings.fanout = 4;
	outerSettings.nodeTriangleBudget = 256;
	outerSettings.embeddedMeshes = outer;
	org::clod::ClusterLODMergeStats outerStats{};
	const org::clod::ClusterLODPrebuildArtifacts top = org::clod::BuildClusterLODMergeHierarchy(geometries, outerItems, outerSettings, &outerStats);
	CHECK(outerStats.embeddedItems == 2u);
	CHECK(top.prebuiltData.externalParts.size() == 2u);
	CHECK(top.prebuiltData.materialSlotCount == 10u); // 7 + 3
	uint32_t outerIntoCopies = 0;
	for (const org::clod::ClusterLODAssemblyInstance& instance : top.prebuiltData.assemblyInstances) {
		if ((instance.flags & org::clod::CLOD_ASSEMBLY_INSTANCE_FLAG_PART_PORTAL) != 0u) {
			CHECK(instance.stackDepth < 2u);
		} else {
			++outerIntoCopies;
			CHECK(instance.targetNode < top.prebuiltData.nodes.size());
		}
	}
	CHECK(outerIntoCopies == 2u + 2u); // its own two, and the two inside the nested root's copy
	CheckPagesRefineInside(top);
}

// A closed, bumpy unit ball of several levels.
org::clod::ClusterLODPrebuildArtifacts BuildBall(uint32_t subdivisions, float bump, org::clod::ClusterLODVoxelForkMode fork, bool skinned = false, uint32_t uvSets = 1u)
{
	namespace VertexLayout = org::clod::VertexLayout;
	const uint32_t flags = (skinned ? org::clod::kVertexSkinned : 0u) | org::clod::kVertexNormals | org::clod::kVertexTexcoords | org::clod::kVertexColors;
	const uint32_t stride = VertexLayout::VertexSize(flags);
	const org::clod::ClusterLODMergeGeometry ball = MakeBlob(subdivisions, 0.0f, 0);
	std::vector<std::byte> vertices(ball.positions.size() * stride);
	for (size_t v = 0; v < ball.positions.size(); ++v) {
		const DirectX::XMFLOAT3 n = ball.positions[v];
		const float r = 1.0f + bump * std::sin(n.x * 17.0f) * std::cos(n.y * 19.0f) + 0.5f * bump * std::sin(n.z * 41.0f);
		const DirectX::XMFLOAT3 p{ n.x * r, n.y * r, n.z * r };
		const DirectX::XMFLOAT4 color{ 1, 1, 1, 1 };
		std::byte* dst = vertices.data() + v * stride;
		std::memcpy(dst + VertexLayout::PositionOffset, &p, sizeof(p));
		std::memcpy(dst + VertexLayout::NormalOffset, &n, sizeof(n));
		std::memcpy(dst + VertexLayout::TexcoordOffset(flags), &ball.uvs[v], sizeof(DirectX::XMFLOAT2));
		std::memcpy(dst + VertexLayout::ColorOffset(flags), &color, sizeof(color));
	}
	org::clod::ClusterLODBuilderSettings settings;
	settings.voxelFork = fork;
	// Skinning vertex: position, normal, joints (2 x uint4), weights (2 x float4). The halves follow a bone each and share the middle.
	constexpr uint32_t kSkinStride = 88u;
	std::vector<std::byte> skinning(skinned ? ball.positions.size() * kSkinStride : 0u);
	for (size_t v = 0; skinned && v < ball.positions.size(); ++v) {
		const std::array<uint32_t, 8> joints{ 0u, 1u };
		const float second = std::clamp(0.5f + 2.0f * ball.positions[v].x, 0.0f, 1.0f);
		const std::array<float, 8> weights{ 1.0f - second, second };
		std::byte* const at = skinning.data() + v * kSkinStride;
		std::memcpy(at, vertices.data() + v * stride + VertexLayout::PositionOffset, 12u);
		std::memcpy(at + 12u, vertices.data() + v * stride + VertexLayout::NormalOffset, 12u);
		std::memcpy(at + 24u, joints.data(), sizeof(joints));
		std::memcpy(at + 56u, weights.data(), sizeof(weights));
	}
	// Set s is the first one plus s.
	std::vector<org::clod::AttributeSetData> sets(uvSets > 1u ? uvSets : 0u);
	for (uint32_t s = 0; s < sets.size(); ++s) {
		sets[s].name = "set" + std::to_string(s);
		for (const DirectX::XMFLOAT2& uv : ball.uvs) sets[s].values.push_back({ uv.x + static_cast<float>(s), uv.y + static_cast<float>(s) });
	}
	org::clod::ClusterLODPrebuildArtifacts built =
		org::clod::BuildClusterLODArtifactsFromGeometry(vertices, stride, skinned ? &skinning : nullptr, skinned ? kSkinStride : 0u, ball.indices, sets, flags, settings);
	built.prebuiltData.vertexFlags = flags; // as a mesh's ingest does
	return built;
}

// The same as a part's cache entry.
std::shared_ptr<const org::clod::CLodMeshAsset> BuildPart(const std::string& name, uint32_t subdivisions, float bump, org::clod::ClusterLODVoxelForkMode fork)
{
	const org::clod::ClusterLODPrebuildArtifacts built = BuildBall(subdivisions, bump, fork);
	org::clod::CLodCacheLoader::MeshCacheIdentity identity{ "merge_test." + name, "/part", "", false };
	CHECK(org::clod::CLodCacheLoader::SavePrebuilt(identity, built.prebuiltData, built.cacheBuildData.AsPayload()));
	std::optional<org::clod::ClusterLODPrebuiltData> loaded = org::clod::CLodCacheLoader::TryLoadPrebuilt(identity);
	CHECK(loaded.has_value());
	return std::make_shared<const org::clod::CLodMeshAsset>(std::move(loaded));
}

// The name of a part whose entry this writes.
org::clod::ClusterLODExternalPart SavedPart(const std::string& path, const org::clod::ClusterLODPrebuildArtifacts& built)
{
	using namespace org::clod;
	ClusterLODPrebuiltData saved;
	CHECK(CLodCacheLoader::SavePrebuiltLocked({ "merge_test.named_part", path, "", false }, built.prebuiltData, built.cacheBuildData.AsPayload(), &saved));
	const ClusterLODCacheSource& source = saved.cacheSource;
	return { .sourceIdentifier = source.sourceIdentifier, .primPath = source.primPath, .subsetName = source.subsetName, .buildConfigHash = source.buildConfigHash };
}

// Placements of parts that an assembly names (a USD assembly): each drawn once in each branch, whatever is in, those that cannot merge
// by a portal that is open at every distance.
void TestAssembly(const char* name, bool forked, uint32_t keptOpenEvery)
{
	using namespace org::clod;
	std::fprintf(stdout, "case assembly, %s\n", name);
	const ClusterLODPrebuildArtifacts ball = BuildBall(24, 0.06f, ClusterLODVoxelForkMode::Off);
	const ClusterLODPrebuildArtifacts other = BuildBall(48, 0.1f, forked ? ClusterLODVoxelForkMode::Forced : ClusterLODVoxelForkMode::Off);
	CHECK(forked == (other.prebuiltData.voxelPageCount != 0u));
	const std::array parts{ SavedPart(std::format("/{} 0", name), ball), SavedPart(std::format("/{} 1", name), other) };
	std::vector<ClusterLODAssemblyInstanceSpec> instances(100u);
	uint32_t keptOpen = 0;
	for (uint32_t i = 0; i < instances.size(); ++i) {
		ClusterLODAssemblyInstanceSpec& spec = instances[i];
		spec.partIndex = i % 3u == 0u ? 1u : 0u;
		const float scale = 1.0f + 0.5f * static_cast<float>(i * 7u % 4u);
		spec.transform = { { scale, 0, 0, static_cast<float>(i % 10u) * 5.0f }, { 0, scale, 0, 0 }, { 0, 0, scale, static_cast<float>(i / 10u) * 5.0f } };
		if (keptOpenEvery != 0u && i % keptOpenEvery == 0u) {
			spec.boneRemapIndices = { i, i + 1u }; // each with its own bones
			++keptOpen;
		}
	}
	ClusterLODMergeStats stats;
	const ClusterLODPrebuildArtifacts built = BuildClusterLODAssembly(parts, instances, ClusterLODAssemblySettings(), &stats);
	const ClusterLODPrebuiltData& data = built.prebuiltData;
	std::fprintf(stdout, "  nodes=%u levels=%u top portals=%u folded=%u groups=%zu portals=%zu\n", stats.nodes, stats.levels, stats.topPortals, stats.foldedItems, data.groups.size(),
		data.assemblyInstances.size());
	CHECK((stats.nodes != 0u) == (keptOpen != instances.size()));
	CHECK(data.externalParts.size() == parts.size());
	const auto position = [](const ClusterLODAssemblyTransform& t) { return std::pair(t.row0.w, t.row2.w); };
	for (uint32_t branch = 1u; branch <= (forked ? 2u : 1u); ++branch) {
		const MergedView view(data, forked ? branch : CLOD_BRANCH_ALL);
		const Sweep sweep = SweepDraws(view);
		CHECK(sweep.opened != 0u && (sweep.merged != 0u) == (stats.nodes != 0u));
		// A placement has one portal in the branch, or none and is among the merged nodes' finest triangles. Portals enter their part's top.
		std::map<std::pair<float, float>, uint32_t> placed;
		uint32_t open = 0;
		for (const auto& [group, instance] : view.portals) {
			const ClusterLODAssemblyInstance& portal = data.assemblyInstances[instance];
			CHECK((portal.flags & CLOD_ASSEMBLY_INSTANCE_FLAG_PART_PORTAL) != 0u && portal.stackDepth < parts.size());
			CHECK(portal.targetNode < (portal.stackDepth == 0u ? ball : other).prebuiltData.nodes.size());
			const auto at = position(data.assemblyTransforms[portal.transformIndex]);
			CHECK(++placed[at] == 1u);
			const auto spec = std::ranges::find_if(instances, [&](const ClusterLODAssemblyInstanceSpec& s) { return position(s.transform) == at; });
			CHECK(spec != instances.end());
			if (spec == instances.end()) continue;
			const bool skinned = !spec->boneRemapIndices.empty();
			CHECK(!skinned || view.StandIn(group) < 0); // nothing merged stands in for what moves
			open += skinned ? 1u : 0u;
			std::vector<uint32_t> bones;
			if (portal.transformIndex < data.assemblyBoneRemaps.size()) {
				const ClusterLODAssemblyBoneRemap& remap = data.assemblyBoneRemaps[portal.transformIndex];
				bones.assign(data.assemblyBoneRemapIndices.begin() + remap.remapIndexBase, data.assemblyBoneRemapIndices.begin() + remap.remapIndexBase + remap.remapIndexCount);
			}
			CHECK(bones == spec->boneRemapIndices);
		}
		CHECK(open == keptOpen);
		if (branch == 1u) CHECK(view.portals.size() + stats.foldedItems == instances.size());
		else CHECK(stats.voxelNodes != 0u || stats.nodes == 0u); // the forked part's placements merge into voxels there
	}
	// What is saved passes the validator (ORGCLOD_VALIDATE_SAVES).
	CLodCacheLoader::MeshCacheIdentity identity{ std::string("merge_test.assembly ") + name, "/assembly", "", false };
	CHECK(CLodCacheLoader::SavePrebuilt(identity, data, built.cacheBuildData.AsPayload()));
}

// The triangles of a cut, in no order, with `slot` added to their material slots.
std::vector<std::array<float, 10>> SortedTriangles(const org::clod::ClusterLODMergeCut& cut, uint32_t slot)
{
	CHECK(cut.valid);
	std::vector<std::array<float, 10>> out;
	const org::clod::ClusterLODMergeGeometry& g = cut.geometry;
	for (size_t i = 0; i + 2u < g.indices.size(); i += 3u) {
		std::array<float, 10>& triangle = out.emplace_back();
		for (int k = 0; k < 3; ++k) std::memcpy(&triangle[k * 3], &g.positions[g.indices[i + k]], sizeof(DirectX::XMFLOAT3));
		triangle[9] = static_cast<float>(slot + (g.triangleSlots.empty() ? 0u : g.triangleSlots[i / 3u]));
	}
	std::ranges::sort(out);
	return out;
}

// Meshes that are joined into one with a material slot each: every cut draws what the same cuts of the meshes draw.
void TestJoinedMesh(const char* name, bool skinned)
{
	using namespace org::clod;
	std::fprintf(stdout, "case joined mesh, %s\n", name);
	const ClusterLODPrebuildArtifacts little = BuildBall(24, 0.06f, ClusterLODVoxelForkMode::Off, skinned), forked = BuildBall(48, 0.1f, ClusterLODVoxelForkMode::Forced, skinned),
		large = BuildBall(64, 0.08f, ClusterLODVoxelForkMode::Off, skinned);
	const std::array<const ClusterLODPrebuildArtifacts*, 3> meshes{ &little, &forked, &large };
	const ClusterLODPrebuildArtifacts joined = JoinClusterLODMeshes(meshes);
	const ClusterLODPrebuiltData& data = joined.prebuiltData;
	CHECK(data.materialSlotCount == meshes.size() && data.voxelPageCount == forked.prebuiltData.voxelPageCount);
	CHECK(skinned || data.voxelPageCount != 0u); // the skinned ball simplifies too well for voxels
	CHECK(data.nodeSkinningInfos.size() == data.nodes.size());
	CHECK(skinned == std::ranges::any_of(data.nodeSkinningInfos, [](const ClusterLODNodeSkinningInfo& info) { return info.boneCount != 0u; }));
	CheckPagesRefineInside(joined);
	for (const uint32_t branch : { CLOD_BRANCH_TRIANGLE, CLOD_BRANCH_VOXEL }) {
		size_t before = SIZE_MAX;
		for (const float error : { 0.0f, 0.01f, 0.05f, std::numeric_limits<float>::infinity() }) {
			std::vector<std::array<float, 10>> expected;
			for (uint32_t slot = 0; slot < meshes.size(); ++slot) {
				const auto triangles = SortedTriangles(ExtractClusterLODMergeCut(*meshes[slot], branch, error), slot);
				expected.insert(expected.end(), triangles.begin(), triangles.end());
			}
			std::ranges::sort(expected);
			CHECK(!expected.empty() && expected.size() <= before);
			before = expected.size();
			CHECK(SortedTriangles(ExtractClusterLODMergeCut(joined, branch, error), 0u) == expected);
		}
	}
	const CLodCacheLoader::MeshCacheIdentity identity{ std::string("merge_test.joined ") + name, "/part", "", false };
	CHECK(CLodCacheLoader::SavePrebuilt(identity, data, joined.cacheBuildData.AsPayload()));
	CHECK(CLodCacheLoader::TryLoadPrebuilt(identity).has_value());

	const auto refused = [](std::span<const ClusterLODPrebuildArtifacts* const> what, const char* reason) {
		try {
			(void)JoinClusterLODMeshes(what);
		} catch (const std::runtime_error& e) {
			return std::string_view(e.what()).contains(reason);
		}
		return false;
	};
	const ClusterLODPrebuildArtifacts other = BuildBall(24, 0.06f, ClusterLODVoxelForkMode::Off, !skinned);
	CHECK(refused(std::array<const ClusterLODPrebuildArtifacts*, 2>{ &little, &other }, "skinned"));
	CHECK(refused(std::array<const ClusterLODPrebuildArtifacts*, 2>{ &little, &joined }, "slots of its own"));
	ClusterLODPrebuildArtifacts many = little;
	many.prebuiltData.groups.resize(0x10000u, little.prebuiltData.groups[0]);
	CHECK(refused(std::array<const ClusterLODPrebuildArtifacts*, 2>{ &little, &many }, "more groups"));
}

// Placements with bones that merge: far nodes stand for them and name the joints of the mesh's skeleton, and a voxel cube has one joint.
// Every cube follows a bone that its cluster lists and lies in the cluster's sphere at rest, so the union of that sphere under each listed bone
// (CLodComputeSkinnedMeshletBounds) holds it in any pose, however far from those that decided which bone it follows. `follows`: the joint that
// stands for each one at a distance.
void CheckPosedCubes(const org::clod::ClusterLODPrebuildArtifacts& built, std::span<const uint32_t> follows)
{
	using namespace org::clod;
	using namespace DirectX;
	std::mt19937 random(7u);
	const auto between = [&](float least, float most) { return std::uniform_real_distribution<float>(least, most)(random); };
	for (const float turn : { 0.25f, 1.5f, XM_PI }) {
		std::vector<XMFLOAT4X4> poses(follows.size());
		for (XMFLOAT4X4& pose : poses) {
			const XMVECTOR axis = XMVectorSet(between(-1.0f, 1.0f), between(-1.0f, 1.0f), 0.1f + between(0.0f, 1.0f), 0.0f);
			XMStoreFloat4x4(&pose, XMMatrixRotationAxis(axis, between(-turn, turn)) * XMMatrixTranslation(between(-turn, turn) * 20.0f, between(-turn, turn) * 20.0f, between(-turn, turn) * 20.0f));
		}
		uint32_t cubes = 0, unlisted = 0, outside = 0, tooManyBones = 0;
		for (const std::vector<std::byte>& bytes : built.cacheBuildData.meshPageBlobs) {
			CLodCache::VoxelPage page;
			if (CLodCache::GetPageKind(bytes) != CLodCache::PageKind::Voxel || !CLodCache::VoxelPage::Parse(bytes, page)) continue;
			for (uint32_t c = 0; c < page.ClusterCount(); ++c) {
				const CLodVoxelClusterRecord cluster = page.Cluster(c);
				std::vector<uint32_t> bones(CLodVoxelClusterBoneCount(cluster));
				std::memcpy(bones.data(), bytes.data() + page.Header().boneIndexStreamOffset + size_t{ CLodVoxelClusterBoneListOffset(cluster) } * sizeof(uint32_t), bones.size() * sizeof(uint32_t));
				tooManyBones += bones.size() > 64u ? 1u : 0u;
				const XMVECTOR center = XMVectorSetW(XMLoadFloat4(&cluster.bounds), 1.0f);
				const auto poseOf = [&](uint32_t bone) { return bone == CLOD_VOXEL_STATIC_BONE_INDEX ? XMMatrixIdentity() : XMLoadFloat4x4(&poses[follows[CLodJointNameJoint({ bone })]]); };
				const float cube = 4.0f * cluster.aabbMinAndVoxelWidth.w;
				for (uint32_t k = 0; k < cluster.cubeCount; ++k) {
					const CLodVoxelCubeRecord record = page.Cube(cluster.firstCube + k);
					++cubes;
					const bool rigid = record.dominantBoneIndex == CLOD_VOXEL_STATIC_BONE_INDEX;
					if (rigid ? (CLodVoxelClusterFlags(cluster) & CLOD_CLUSTER_CULL_FLAG_RIGID_COMPONENT) == 0u && !bones.empty() : std::ranges::find(bones, record.dominantBoneIndex) == bones.end()) {
						++unlisted;
						continue;
					}
					const XMMATRIX pose = poseOf(record.dominantBoneIndex);
					const XMVECTOR posedCenter = XMVector3TransformCoord(center, pose);
					for (uint32_t corner = 0; corner < 8u; ++corner) {
						const auto at = [&](float least, uint32_t axis) { return least + (static_cast<float>(record.cubeCoord >> (10u * axis) & 0x3FFu) + static_cast<float>(corner >> axis & 1u)) * cube; };
						const XMVECTOR p = XMVectorSet(at(cluster.aabbMinAndVoxelWidth.x, 0u), at(cluster.aabbMinAndVoxelWidth.y, 1u), at(cluster.aabbMinAndVoxelWidth.z, 2u), 1.0f);
						outside += XMVectorGetX(XMVector3Length(XMVectorSubtract(XMVector3TransformCoord(p, pose), posedCenter))) <= cluster.bounds.w * 1.001f + 1e-3f ? 0u : 1u;
					}
				}
			}
		}
		if (unlisted + outside + tooManyBones != 0u) std::fprintf(stderr, "turned up to %.2f: %u cubes, %u of a bone that is not listed, %u corners outside, %u clusters of too many bones\n", turn, cubes, unlisted, outside, tooManyBones);
		CHECK(cubes != 0u && unlisted == 0u && outside == 0u && tooManyBones == 0u);
	}
}

void TestMergedBones(const char* name, org::clod::ClusterLODVoxelForkMode fork)
{
	using namespace org::clod;
	std::fprintf(stdout, "case merged bones, %s\n", name);
	const ClusterLODPrebuildArtifacts ball = BuildBall(40, 0.3f, fork, true);
	const bool forked = ball.prebuiltData.voxelPageCount != 0u;
	CHECK(forked == (fork == ClusterLODVoxelForkMode::Forced));
	const std::array parts{ SavedPart(std::format("/merged bones {}", name), ball) };
	// A root, and two joints for each ball: its two halves, both under the root.
	constexpr uint32_t kBalls = 16u;
	std::vector<ClusterLODMergeJoint> joints(1u + 2u * kBalls);
	std::vector<ClusterLODAssemblyInstanceSpec> instances(kBalls);
	for (uint32_t i = 0; i < kBalls; ++i) {
		instances[i].transform.row0.w = 1.5f * static_cast<float>(i % 8u);
		instances[i].transform.row2.w = 1.5f * static_cast<float>(i / 8u);
		instances[i].boneRemapIndices = { 1u + 2u * i, 2u + 2u * i };
		for (const uint32_t j : instances[i].boneRemapIndices) {
			joints[j].parent = 0u;
			joints[j].pivot = { instances[i].transform.row0.w, 0.0f, instances[i].transform.row2.w };
		}
	}
	ClusterLODMergeSettings settings = ClusterLODAssemblySettings();
	settings.voxelRaysPerCell = 12u; // which cells there are is no matter here
	settings.minNodeDrawWindow = 8.0f; // no nodes finer than the bones need
	const std::span<const ClusterLODMergeJoint> skeleton(joints);
	settings.skeletons = { &skeleton, 1u };
	ClusterLODMergeStats stats{}, open{};
	uint32_t nodesSeen = 0, cubesOfManyJoints = 0, wrongJoints = 0, wrongSums = 0, wrongCubeCounts = 0;
	settings.onNode = [&](const ClusterLODMergeNodeView& node) {
		++nodesSeen;
		for (const ClusterLODMergeInfluences& of : node.node.influences) {
			float sum = 0.0f;
			for (uint32_t k = 0; k < 8u; ++k) {
				if (of.weights[k] <= 0.0f) continue;
				wrongJoints += of.joints[k] == 0u || of.joints[k] >= joints.size() ? 1u : 0u; // nothing gives up a joint for its parent
				sum += of.weights[k];
			}
			wrongSums += std::fabs(sum - 1.0f) < 1e-3f ? 0u : 1u;
		}
		for (const ClusterLODMergeNodeView::Voxels& voxels : node.voxels) {
			std::map<std::array<uint32_t, 3>, std::set<uint32_t>> jointsOfCube;
			for (const VoxelCell& cell : voxels.payload->activeCells) jointsOfCube[{ cell.x / 4u, cell.y / 4u, cell.z / 4u }].insert(cell.dominantBoneIndex);
			size_t cubes = 0;
			for (const auto& [cube, of] : jointsOfCube) {
				cubes += of.size();
				cubesOfManyJoints += of.size() > 1u ? 1u : 0u;
			}
			wrongCubeCounts += cubes == voxels.cubes ? 0u : 1u;
		}
	};
	const ClusterLODPrebuildArtifacts built = BuildClusterLODAssembly(parts, instances, settings, &stats);
	(void)BuildClusterLODAssembly(parts, instances, ClusterLODAssemblySettings(), &open);
	CHECK(open.nodes == 0u && open.topPortals == kBalls); // without joints, as ever
	CHECK(stats.nodes != 0u && stats.topPortals == 0u && nodesSeen == stats.skinnedNodes);
	CHECK(forked == (stats.voxelNodes != 0u) && forked == (cubesOfManyJoints != 0u));
	CHECK(wrongJoints == 0u && wrongSums == 0u && wrongCubeCounts == 0u);
	CheckPagesRefineInside(built);
	if (forked) {
		std::vector<uint32_t> own(joints.size()), few(joints.size(), 0u);
		std::iota(own.begin(), own.end(), 0u);
		for (uint32_t j = 1; j < few.size(); ++j) few[j] = joints[j].parent; // a smaller skeleton at a distance: all follow the root
		CheckPosedCubes(built, own);
		CheckPosedCubes(built, few);
	}
	const ClusterLODMergeCut top = ExtractClusterLODMergeCut(built, CLOD_BRANCH_TRIANGLE, std::numeric_limits<float>::infinity());
	CHECK(top.valid && !top.geometry.indices.empty() && top.geometry.influences.size() == top.geometry.positions.size());
	for (const ClusterLODMergeInfluences& of : top.geometry.influences) {
		for (uint32_t k = 0; k < 8u; ++k) CHECK(of.weights[k] <= 0.0f || of.joints[k] < joints.size());
	}
	CHECK(CLodCacheLoader::SavePrebuilt({ "merge_test.merged_bones", std::format("/{}", name), "", false }, built.prebuiltData, built.cacheBuildData.AsPayload()));
	CHECK(CLodCacheLoader::TryLoadPrebuilt({ "merge_test.merged_bones", std::format("/{}", name), "", false }).has_value());

	// Cubes follow one bone where that is near enough, however the balls are cut.
	if (forked) {
		struct Seen
		{
			size_t cells = 0, cubes = 0, places = 0;
		};
		const auto build = [&](float stray) {
			Seen seen;
			settings.voxelBoneStray = stray;
			settings.onNode = [&](const ClusterLODMergeNodeView& node) {
				for (const ClusterLODMergeNodeView::Voxels& voxels : node.voxels) {
					std::set<std::array<uint32_t, 5>> cubes;
					std::set<std::array<uint32_t, 4>> places;
					for (const VoxelCell& cell : voxels.payload->activeCells) {
						const std::array<uint32_t, 4> place{ static_cast<uint32_t>(cell.refinedGroup), cell.x / 4u, cell.y / 4u, cell.z / 4u };
						cubes.insert({ place[0], place[1], place[2], place[3], cell.dominantBoneIndex });
						places.insert(place);
					}
					seen.cells += voxels.payload->activeCells.size();
					seen.cubes += cubes.size();
					seen.places += places.size();
				}
			};
			(void)BuildClusterLODAssembly(parts, instances, settings, &open);
			return seen;
		};
		const Seen apart = build(0.0f), shared = build(1000.0f);
		std::fprintf(stdout, "  a cube for each bone %zu, one a place %zu of %zu places; cells %zu and %zu\n", apart.cubes, shared.cubes, shared.places, apart.cells, shared.cells);
		CHECK(apart.cubes > apart.places && shared.cubes == shared.places);
		// A cube has its one bone before it is thinned: where all may follow any bone, cells and cubes are those of a skeleton of one joint.
		const std::vector<ClusterLODAssemblyInstanceSpec> ofTwoJoints = instances;
		const float bytes = std::exchange(settings.voxelMergeBytes, 1e6f); // the same nodes, whatever bones cost
		const Seen halves = build(1000.0f);
		for (ClusterLODAssemblyInstanceSpec& instance : instances) instance.boneRemapIndices = { 1u, 1u };
		const Seen whole = build(1000.0f);
		std::fprintf(stdout, "  two joints a ball: %zu cells in %zu cubes, one for all %zu in %zu\n", halves.cells, halves.cubes, whole.cells, whole.cubes);
		CHECK(halves.cells == whole.cells && halves.cubes == whole.cubes && whole.cells != 0u);
		instances = ofTwoJoints;
		settings.voxelMergeBytes = bytes;
		settings.voxelBoneStray = ClusterLODMergeSettings{}.voxelBoneStray;
	}

	// A placement that says nothing of its bones cannot follow the skeleton, and one that its host keeps open does not merge either.
	settings.onNode = {};
	instances[0].boneRemapIndices.clear();
	instances[1].keepOpen = true;
	(void)BuildClusterLODAssembly(parts, instances, settings, &open);
	CHECK(open.topPortals == 2u && open.nodes != 0u);
}

// Far nodes over more bones than a cluster may name, with a cube for each: the clusters end before.
void TestClusterBones()
{
	using namespace org::clod;
	std::fprintf(stdout, "case cluster bones\n");
	constexpr uint32_t kSide = 8u;
	const std::array parts{ SavedPart("/cluster bones", BuildBall(40, 0.3f, ClusterLODVoxelForkMode::Forced, true)) };
	std::vector<ClusterLODMergeJoint> joints(1u + 2u * kSide * kSide);
	std::vector<ClusterLODAssemblyInstanceSpec> instances(kSide * kSide);
	for (uint32_t i = 0; i < instances.size(); ++i) {
		instances[i].transform.row0.w = 1.5f * static_cast<float>(i % kSide);
		instances[i].transform.row2.w = 1.5f * static_cast<float>(i / kSide);
		instances[i].boneRemapIndices = { 1u + 2u * i, 2u + 2u * i };
		for (const uint32_t j : instances[i].boneRemapIndices) {
			joints[j].parent = 0u;
			joints[j].pivot = { instances[i].transform.row0.w, 0.0f, instances[i].transform.row2.w };
		}
	}
	ClusterLODMergeSettings settings = ClusterLODAssemblySettings();
	settings.voxelRaysPerCell = 12u; // which cells there are is no matter here
	settings.minNodeDrawWindow = 32.0f; // only far nodes
	settings.voxelBoneStray = 0.0f;
	const std::span<const ClusterLODMergeJoint> skeleton(joints);
	settings.skeletons = { &skeleton, 1u };
	std::vector<ClusterLODMergeVoxelLevel> levels;
	settings.voxelLevels = &levels;
	const ClusterLODPrebuildArtifacts built = BuildClusterLODAssembly(parts, instances, settings);
	PrintVoxelLevels(levels);
	CHECK(std::ranges::any_of(levels, [](const ClusterLODMergeVoxelLevel& level) { return level.clustersAtBoneLimit != 0u; }));
	std::vector<uint32_t> own(joints.size());
	std::iota(own.begin(), own.end(), 0u);
	CheckPosedCubes(built, own);
}

// Placements that follow two skeletons, every other one the same: no cluster names bones of both, and each skeleton's merge among themselves.
void TestMergedBonesOfTwoSkeletons(const char* name, org::clod::ClusterLODVoxelForkMode fork)
{
	using namespace org::clod;
	std::fprintf(stdout, "case merged bones of two skeletons, %s\n", name);
	const std::array parts{ SavedPart(std::format("/two skeletons {}", name), BuildBall(40, 0.3f, fork, true)) };
	constexpr uint32_t kBalls = 16u;
	std::array<std::vector<ClusterLODMergeJoint>, 2> joints; // a root, and two joints for each of its balls
	std::vector<ClusterLODAssemblyInstanceSpec> instances(kBalls);
	for (std::vector<ClusterLODMergeJoint>& skeleton : joints) skeleton.resize(1u);
	for (uint32_t i = 0; i < kBalls; ++i) {
		const uint32_t slot = (i + i / 8u) % 2u;
		instances[i].transform.row0.w = 1.5f * static_cast<float>(i % 8u);
		instances[i].transform.row2.w = 1.5f * static_cast<float>(i / 8u);
		instances[i].skinBase = slot;
		for (uint32_t half = 0; half < 2u; ++half) {
			instances[i].boneRemapIndices.push_back(static_cast<uint32_t>(joints[slot].size()));
			joints[slot].push_back({ .parent = 0u, .pivot = { instances[i].transform.row0.w, 0.0f, instances[i].transform.row2.w } });
		}
	}
	const std::array<std::span<const ClusterLODMergeJoint>, 2> skeletons{ joints[0], joints[1] };
	ClusterLODMergeSettings settings = ClusterLODAssemblySettings();
	settings.voxelRaysPerCell = 12u; // which cells there are is no matter here
	settings.minNodeDrawWindow = 8.0f; // no nodes finer than the bones need
	settings.skeletons = skeletons;
	ClusterLODMergeStats stats{};
	const ClusterLODPrebuildArtifacts built = BuildClusterLODAssembly(parts, instances, settings, &stats);
	CHECK(stats.nodes != 0u && stats.topPortals == 0u);
	CheckPagesRefineInside(built);

	std::array<uint32_t, 2> clusters{}, voxelClusters{};
	uint32_t wrong = 0, unposed = 0;
	for (const std::vector<std::byte>& bytes : built.cacheBuildData.meshPageBlobs) {
		std::string error;
		if (CLodCache::GetPageKind(bytes) == CLodCache::PageKind::Triangle) {
			CLodCache::TrianglePage page;
			CHECK(CLodCache::TrianglePage::Parse(bytes, page, &error)); // with the slots of the listed bones
			std::vector<std::byte> mixed = bytes; // a bone that the first cluster lists, in another slot
			CLodPageHeader header;
			std::memcpy(&header, mixed.data(), sizeof(header));
			mixed[header.boneIndexStreamOffset + size_t{ CLodDescBoneListOffset(page.Meshlet(0).descriptor) } * sizeof(uint32_t) + 3u] ^= std::byte{ 0x80 };
			CLodCache::TrianglePage refused;
			CHECK(!CLodCache::TrianglePage::Parse(mixed, refused, &error));
			for (uint32_t m = 0; m < page.MeshletCount(); ++m) {
				const CLodCache::TriangleMeshlet meshlet = page.Meshlet(m);
				const uint32_t slot = CLodDescSkeletonSlot(meshlet.descriptor);
				if (slot < 2u) ++clusters[slot];
				for (uint32_t v = 0; v < meshlet.vertexCount; ++v) {
					const auto [names, weights] = page.Influences(meshlet, v);
					float sum = 0.0f;
					for (uint32_t k = 0; k < 8u; ++k) {
						if (weights[k] <= 0.0f) continue;
						sum += weights[k];
						wrong += slot < 2u && CLodJointNameSlot({ names[k] }) == slot && CLodJointNameJoint({ names[k] }) < joints[slot].size() ? 0u : 1u;
					}
					unposed += sum > 0.99f ? 0u : 1u;
				}
			}
			continue;
		}
		if (CLodCache::GetPageKind(bytes) != CLodCache::PageKind::Voxel) continue;
		CLodCache::VoxelPage page;
		CHECK(CLodCache::VoxelPage::Parse(bytes, page, &error));
		for (uint32_t c = 0; c < page.ClusterCount(); ++c) {
			const uint32_t slot = CLodVoxelClusterSkeletonSlot(page.Cluster(c));
			if (slot < 2u) ++voxelClusters[slot];
		}
	}
	CHECK(wrong == 0u && unposed == 0u && clusters[0] != 0u && clusters[1] != 0u);
	CHECK(stats.voxelNodes == 0u || (voxelClusters[0] != 0u && voxelClusters[1] != 0u));

	const CLodCacheLoader::MeshCacheIdentity identity{ "merge_test.two_skeletons", std::format("/{}", name), "", false };
	CHECK(CLodCacheLoader::SavePrebuilt(identity, built.prebuiltData, built.cacheBuildData.AsPayload()));
	const auto loaded = CLodCacheLoader::TryLoadPrebuilt(identity);
	CHECK(loaded && loaded->assemblyBoneRemaps.size() == built.prebuiltData.assemblyBoneRemaps.size());
	if (!loaded) return;
	std::array<uint32_t, 2> placements{};
	for (size_t i = 0; i < loaded->assemblyBoneRemaps.size(); ++i) {
		const ClusterLODAssemblyBoneRemap& remap = loaded->assemblyBoneRemaps[i];
		CHECK(remap.skinBase == built.prebuiltData.assemblyBoneRemaps[i].skinBase);
		if (remap.remapIndexCount != 0u && remap.skinBase < 2u) ++placements[remap.skinBase];
	}
	CHECK(placements[0] != 0u && placements[1] != 0u);

	instances[0].skinBase = 2u; // no such skeleton
	try {
		(void)BuildClusterLODAssembly(parts, instances, settings, &stats);
		CHECK(false);
	} catch (const std::runtime_error&) {
	}
}

// Parts with further UV sets merge, with others that have fewer: a node's vertices have each item's sets, and (0, 0) in those it has not.
void TestMergedUvSets()
{
	using namespace org::clod;
	std::fprintf(stdout, "case merged UV sets\n");
	const std::array parts{ SavedPart("/uv sets 0", BuildBall(24, 0.06f, ClusterLODVoxelForkMode::Off, false, 3u)), SavedPart("/uv sets 1", BuildBall(24, 0.09f, ClusterLODVoxelForkMode::Off)) };
	std::vector<ClusterLODAssemblyInstanceSpec> instances(64u);
	for (uint32_t i = 0; i < instances.size(); ++i) {
		instances[i].partIndex = instances[i].materialBase = i % 2u;
		instances[i].transform.row0.w = 2.5f * static_cast<float>(i % 8u);
		instances[i].transform.row2.w = 2.5f * static_cast<float>(i / 8u);
	}
	ClusterLODMergeSettings settings = ClusterLODAssemblySettings();
	settings.voxelRaysPerCell = 12u; // which cells there are is no matter here
	settings.materialSlotCount = 2u;
	ClusterLODMergeStats stats{};
	const ClusterLODPrebuildArtifacts built = BuildClusterLODAssembly(parts, instances, settings, &stats);
	CHECK(stats.nodes != 0u && stats.topPortals == 0u);
	const ClusterLODMergeCut top = ExtractClusterLODMergeCut(built, CLOD_BRANCH_ALL, std::numeric_limits<float>::infinity());
	CHECK(top.valid && top.geometry.moreUvSets == 2u && top.geometry.moreUvs.size() == 2u * top.geometry.positions.size());
	if (!top.valid || top.geometry.moreUvSets != 2u) return;
	std::array<uint32_t, 2> triangles{};
	uint32_t wrong = 0;
	for (size_t t = 0; t < top.geometry.triangleSlots.size(); ++t) {
		const uint32_t slot = top.geometry.triangleSlots[t];
		++triangles[slot];
		for (uint32_t k = 0; k < 3u; ++k) {
			const uint32_t v = top.geometry.indices[t * 3u + k];
			for (uint32_t s = 1; s <= 2u; ++s) {
				const DirectX::XMFLOAT2 uv = top.geometry.moreUvs[size_t{ v } * 2u + s - 1u];
				const float u = slot == 0u ? top.geometry.uvs[v].x + static_cast<float>(s) : 0.0f, w = slot == 0u ? top.geometry.uvs[v].y + static_cast<float>(s) : 0.0f;
				wrong += std::fabs(uv.x - u) < 0.01f && std::fabs(uv.y - w) < 0.01f ? 0u : 1u;
			}
		}
	}
	CHECK(triangles[0] != 0u && triangles[1] != 0u && wrong == 0u);
	CHECK(CLodCacheLoader::SavePrebuilt({ "merge_test.merged_uv_sets", "/assembly", "", false }, built.prebuiltData, built.cacheBuildData.AsPayload()));
}

// A cluster can wait for no more pages than a link names: a node over items of more parts than that has several sets of children.
void TestLinkPages()
{
	using namespace org::clod;
	std::fprintf(stdout, "case link pages\n");
	const ClusterLODPrebuildArtifacts ball = BuildBall(48, 0.1f, ClusterLODVoxelForkMode::Forced); // what a node's voxels replace is one set
	CHECK(ball.prebuiltData.voxelPageCount != 0u);
	std::vector<ClusterLODExternalPart> parts;
	std::vector<ClusterLODAssemblyInstanceSpec> instances(36u); // near enough to be one node, over more parts than a link can name
	for (uint32_t i = 0; i < instances.size(); ++i) {
		parts.push_back(SavedPart(std::format("/link pages {}", i), ball));
		instances[i].partIndex = i;
		instances[i].transform.row0.w = 0.5f * static_cast<float>(i % 6u);
		instances[i].transform.row2.w = 0.5f * static_cast<float>(i / 6u);
	}
	ClusterLODMergeSettings settings = ClusterLODAssemblySettings();
	settings.voxelRaysPerCell = 12u; // which cells there are is no matter here
	settings.fanout = 2u * CLOD_LINK_MAX_TARGETS;
	settings.minNodeDrawWindow = 8.0f; // the first nodes of voxels are over many parts
	std::vector<ClusterLODMergeVoxelLevel> voxelLevels;
	settings.voxelLevels = &voxelLevels;
	ClusterLODMergeStats stats{};
	const ClusterLODPrebuildArtifacts built = BuildClusterLODAssembly(parts, instances, settings, &stats);
	PrintVoxelLevels(voxelLevels);
	CHECK(stats.nodes != 0u && stats.topPortals == 0u);
	CHECK(std::ranges::any_of(voxelLevels, [](const ClusterLODMergeVoxelLevel& level) { return level.sets > level.nodes; }));
	CHECK(CLodCacheLoader::SavePrebuilt({ "merge_test.link_pages", "/assembly", "", false }, built.prebuiltData, built.cacheBuildData.AsPayload()));
}

// Placements of a part with several material slots in an assembly whose host gives the palette: each has its own first slot.
void TestAssemblyPalette()
{
	using namespace org::clod;
	std::fprintf(stdout, "case assembly palette\n");
	const ClusterLODPrebuildArtifacts a = BuildBall(24, 0.06f, ClusterLODVoxelForkMode::Off), b = BuildBall(24, 0.09f, ClusterLODVoxelForkMode::Off);
	const std::array parts{ SavedPart("/palette 0", JoinClusterLODMeshes(std::array{ &a, &b })), SavedPart("/palette 1", a) };
	std::vector<ClusterLODAssemblyInstanceSpec> instances(40u);
	std::map<std::pair<float, float>, uint32_t> bases;
	for (uint32_t i = 0; i < instances.size(); ++i) {
		instances[i].partIndex = i % 4u == 0u ? 1u : 0u;
		instances[i].materialBase = i % 4u == 0u ? 6u : 2u * (i % 3u); // the joined part: 0-1, 2-3, 4-5
		instances[i].transform.row0.w = 5.0f * static_cast<float>(i % 8u);
		instances[i].transform.row2.w = 5.0f * static_cast<float>(i / 8u);
		bases[{ instances[i].transform.row0.w, instances[i].transform.row2.w }] = instances[i].materialBase;
	}
	ClusterLODMergeSettings settings = ClusterLODAssemblySettings();
	settings.voxelRaysPerCell = 12u; // which cells there are is no matter here
	settings.materialSlotCount = 7u;
	const ClusterLODPrebuildArtifacts built = BuildClusterLODAssembly(parts, instances, settings);
	CHECK(built.prebuiltData.materialSlotCount == 7u);
	CHECK(!built.prebuiltData.assemblyInstances.empty());
	for (const ClusterLODAssemblyInstance& portal : built.prebuiltData.assemblyInstances) {
		const ClusterLODAssemblyTransform& at = built.prebuiltData.assemblyTransforms[portal.transformIndex];
		CHECK(built.prebuiltData.assemblyTransformMaterialBases[portal.transformIndex] == bases.at({ at.row0.w, at.row2.w }));
	}
	// Above every portal, each merged triangle has the slot of the ball that it stands for.
	const ClusterLODMergeCut top = ExtractClusterLODMergeCut(built, CLOD_BRANCH_ALL, std::numeric_limits<float>::infinity());
	CHECK(top.valid && !top.geometry.triangleSlots.empty());
	std::set<uint16_t> used;
	for (size_t t = 0; t < top.geometry.triangleSlots.size(); ++t) {
		const DirectX::XMFLOAT3& p = top.geometry.positions[top.geometry.indices[t * 3u]];
		const uint32_t base = bases.at({ 5.0f * std::round(p.x / 5.0f), 5.0f * std::round(p.z / 5.0f) });
		const uint16_t slot = top.geometry.triangleSlots[t];
		CHECK(slot >= base && slot < base + (base == 6u ? 1u : 2u));
		used.insert(slot);
	}
	CHECK(used.size() == 7u);
	CHECK(CLodCacheLoader::SavePrebuilt({ "merge_test.assembly_palette", "/assembly", "", false }, built.prebuiltData, built.cacheBuildData.AsPayload()));
	settings.materialSlotCount = 6u;
	bool refused = false;
	try {
		(void)BuildClusterLODAssembly(parts, instances, settings);
	} catch (const std::runtime_error&) {
		refused = true;
	}
	CHECK(refused);
}

// The entry of an assembly can be used only while the parts that its portals open are those it was built against.
void TestAssemblyEntry()
{
	using namespace org::clod;
	std::fprintf(stdout, "case assembly entry\n");
	const ClusterLODPrebuildArtifacts rigid = BuildBall(24, 0.06f, ClusterLODVoxelForkMode::Off), skinned = BuildBall(24, 0.08f, ClusterLODVoxelForkMode::Off, true);
	const std::vector<ClusterLODExternalPart> names{ SavedPart("/rigid", rigid), SavedPart("/skinned", skinned) };
	std::vector<ClusterLODAssemblyInstanceSpec> instances(5u);
	for (uint32_t i = 0; i < instances.size(); ++i) {
		instances[i].partIndex = 1u;
		instances[i].transform.row0.w = 3.0f * static_cast<float>(i);
		instances[i].boneRemapIndices = { 2u * i, 2u * i + 1u };
	}
	const ClusterLODPrebuildArtifacts built = BuildClusterLODAssembly(names, instances);
	const ClusterLODPrebuiltData& data = built.prebuiltData;
	CHECK(data.nodeSkinningInfos.size() == data.nodes.size()); // a skinned draw is culled by them
	const CLodCacheLoader::MeshCacheIdentity identity{ "merge_test.assembly_entry", "/assembly", "", false };
	const auto save = [&] { return CLodCacheLoader::SavePrebuiltLocked(identity, data, built.cacheBuildData.AsPayload()); };
	CHECK(save());
	const auto read = CLodCacheLoader::TryLoadPrebuilt(identity);
	CHECK(read.has_value() && read->externalParts.size() == 2u && read->externalParts[0].content == 0u && read->externalParts[1] == data.externalParts[1]);
	const auto key = [&](uint32_t part) { return CLodCache::CacheKey{ names[part].sourceIdentifier, names[part].primPath, names[part].subsetName }; };
	CHECK(CLodCache::Remove(key(0u), names[0].buildConfigHash)); // no portal opens it
	CHECK(CLodCacheLoader::TryLoadPrebuilt(identity).has_value());
	CHECK(CLodCache::Remove(key(1u), names[1].buildConfigHash));
	CHECK(!CLodCacheLoader::TryLoadPrebuilt(identity).has_value());
	CHECK(CLodCache::Save(key(1u), names[1].buildConfigHash, skinned.prebuiltData, skinned.cacheBuildData.AsPayload()));
	CHECK(save());
	CHECK(CLodCacheLoader::TryLoadPrebuilt(identity).has_value()); // the same part again
	CHECK(CLodCache::Remove(key(1u), names[1].buildConfigHash));
	CHECK(CLodCache::Save(key(1u), names[1].buildConfigHash, rigid.prebuiltData, rigid.cacheBuildData.AsPayload()));
	CHECK(!CLodCacheLoader::TryLoadPrebuilt(identity).has_value());
}

// How often a closed surface goes round a point: 1 for one closed surface, 0 for none, 2 for two, and no whole number for one with
// a hole or an overlap.
double Winding(const org::clod::ClusterLODMergeGeometry& g, DirectX::XMFLOAT3 point)
{
	double total = 0.0;
	for (size_t i = 0; i + 2u < g.indices.size(); i += 3u) {
		double v[3][3], length[3];
		for (int k = 0; k < 3; ++k) {
			const DirectX::XMFLOAT3& p = g.positions[g.indices[i + k]];
			v[k][0] = static_cast<double>(p.x) - point.x;
			v[k][1] = static_cast<double>(p.y) - point.y;
			v[k][2] = static_cast<double>(p.z) - point.z;
			length[k] = std::sqrt(v[k][0] * v[k][0] + v[k][1] * v[k][1] + v[k][2] * v[k][2]);
		}
		const auto dot = [&](int a, int b) { return v[a][0] * v[b][0] + v[a][1] * v[b][1] + v[a][2] * v[b][2]; };
		const double determinant = v[0][0] * (v[1][1] * v[2][2] - v[1][2] * v[2][1]) - v[0][1] * (v[1][0] * v[2][2] - v[1][2] * v[2][0]) +
			v[0][2] * (v[1][0] * v[2][1] - v[1][1] * v[2][0]);
		total += 2.0 * std::atan2(determinant, length[0] * length[1] * length[2] + dot(0, 1) * length[2] + dot(1, 2) * length[0] + dot(2, 0) * length[1]);
	}
	return total / (4.0 * 3.14159265358979323846);
}

// How often each item of a branch is drawn when the renderer asks for the same error everywhere: by its open portal and by the drawn
// nodes above it. Items without a portal (folded) are not counted.
std::vector<uint32_t> Drawers(const org::clod::ClusterLODPrebuiltData& data, uint32_t branch, float error)
{
	const MergedView view(data, branch);
	std::vector<uint32_t> out;
	for (const auto& [group, instance] : view.portals) {
		out.push_back(view.Draws(view.Chain(group), [&](uint32_t g) { return data.groups[g].bounds.error > error; }, [](uint32_t) { return true; }, [](uint32_t) { return true; }));
	}
	return out;
}

// Breaks a saved part's file in every way the format forbids. rules: by rule, whether some part so far had what it takes to break it.
void CheckPartFile(const org::clod::CLodCache::CacheData& saved, std::map<std::string, bool>& rules)
{
	using namespace org::clod;
	clod_test::PartFile file{ saved.prebuiltData, saved.partIndex, {} };
	std::ifstream container;
	uint32_t pageCount = 0;
	CHECK(CLodCache::OpenContainerFile(saved.prebuiltData.cacheSource, container, pageCount));
	for (const CLodCache::PartIndexPage& page : file.index.pages) {
		std::vector<std::byte>& bytes = file.pages.emplace_back(page.bytes);
		container.seekg(static_cast<std::streamoff>(page.offset));
		CHECK(container.read(reinterpret_cast<char*>(bytes.data()), page.bytes).good());
	}
	clod_test::PartFileRules test(std::move(file), CLodCache::CachedParts());
	test.Run();
	CHECK(test.failures == 0);
	for (const auto& [rule, broken] : test.rules) rules[rule] |= broken;
}

// Merges of real parts, each item entering its part at the level its size asks for.
void TestEntryLevels()
{
	std::fprintf(stdout, "case entry levels\n");
	using namespace org::clod;
	const std::vector<std::shared_ptr<const CLodMeshAsset>> parts{
		BuildPart("plain", 40, 0.06f, ClusterLODVoxelForkMode::Off),
		BuildPart("forked", 48, 0.1f, ClusterLODVoxelForkMode::Forced),
	};
	std::vector<ClusterLODMergePartInfo> infos;
	for (const auto& part : parts) infos.push_back(DescribeClusterLODMergePart(*part, false));
	CHECK(DescribeClusterLODMergePart(*parts[0], true).reason == "skinned");
	CHECK(infos[0].valid && infos[1].valid && !infos[0].hasVoxelBranch && infos[1].hasVoxelBranch);
	CHECK(infos[0].finestTriangles == 40u * 40u * 12u && infos[1].finestTriangles == 48u * 48u * 12u);

	// Every cut of a part, on both branches.
	for (size_t p = 0; p < parts.size(); ++p) {
		const std::vector<float>& errors = infos[p].cutErrors;
		std::fprintf(stdout, "  part %zu: %zu cuts, errors %g to %g\n", p, errors.size(), errors.empty() ? 0.0f : errors.front(), errors.empty() ? 0.0f : errors.back());
		CHECK(errors.size() >= 3u);
		for (const uint32_t branch : { CLOD_BRANCH_TRIANGLE, CLOD_BRANCH_VOXEL }) {
			size_t last = SIZE_MAX;
			const size_t step = (std::max)(errors.size() / 12u, size_t{ 1 });
			std::vector<float> asked{ 0.0f };
			for (size_t i = 0; i < errors.size(); i += step) asked.push_back(errors[i]);
			asked.push_back(errors.back());
			asked.push_back(std::numeric_limits<float>::infinity());
			for (const float maxError : asked) {
				const ClusterLODMergeCut cut = ExtractClusterLODMergeCut(*parts[p], branch, maxError, {});
				CHECK(cut.valid);
				CHECK(cut.geometry.error <= maxError);
				CHECK(std::abs(Winding(cut.geometry, { 0, 0, 0 }) - 1.0) < 1e-3);
				const size_t triangles = cut.geometry.indices.size() / 3u;
				CHECK(triangles <= last);
				last = triangles;
				if (maxError == 0.0f) CHECK(triangles == infos[p].finestTriangles && cut.geometry.error == 0.0f);
				// An error between two changes gives the cut at the lower one.
				const float shared = infos[p].CutErrorWithin(maxError);
				CHECK(shared <= maxError);
				const ClusterLODMergeCut same = ExtractClusterLODMergeCut(*parts[p], branch, shared, {});
				CHECK(same.geometry.indices == cut.geometry.indices && same.geometry.error == cut.geometry.error);
			}
			if (branch == CLOD_BRANCH_VOXEL && infos[p].hasVoxelBranch) {
				// The voxels' levels go on past the triangles they were made from.
				const ClusterLODMergeCut coarsest = ExtractClusterLODMergeCut(*parts[p], branch, errors.back(), {});
				const ClusterLODMergeCut triangle = ExtractClusterLODMergeCut(*parts[p], CLOD_BRANCH_TRIANGLE, errors.back(), {});
				CHECK(coarsest.geometry.indices.size() > triangle.geometry.indices.size());
			}
		}
	}

	// A field of both parts at sizes a factor of 16 apart. The cuts are shared by part, branch and level.
	struct Field
	{
		std::vector<ClusterLODMergeGeometry> geometries;
		std::map<std::tuple<uint32_t, uint32_t, float>, uint32_t> cuts;
		std::vector<ClusterLODMergeItem> items;
	};
	const auto makeField = [&](const ClusterLODMergeSettings& settings, bool forked, float offset) {
		Field field;
		for (int z = 0; z < 6; ++z) {
			for (int x = 0; x < 6; ++x) {
				const uint32_t p = forked ? static_cast<uint32_t>((x + z) & 1) : 0u;
				ClusterLODMergeItem item;
				item.part = p;
				item.partNode = infos[p].topNode;
				item.partTraversalDepth = infos[p].traversalDepth;
				item.partLodSphere = infos[p].lodSphere;
				item.materialBase = p;
				const float scale = std::ldexp(0.5f, (x * 7 + z * 3) % 5);
				DirectX::XMStoreFloat4x4(&item.partToHierarchy,
					DirectX::XMMatrixScaling(scale, scale, scale) * DirectX::XMMatrixTranslation(offset + x * 24.0f, 0.0f, z * 24.0f));
				const float entry = infos[p].CutErrorWithin(ClusterLODMergeEntryError(settings, infos[p].radius, item.partToHierarchy));
				const auto cut = [&](uint32_t branch) {
					const auto [it, added] = field.cuts.try_emplace({ p, branch, entry }, static_cast<uint32_t>(field.geometries.size()));
					if (added) field.geometries.push_back(ExtractClusterLODMergeCut(*parts[p], branch, entry, {}).geometry);
					return it->second;
				};
				item.geometry = cut(CLOD_BRANCH_TRIANGLE);
				if (infos[p].hasVoxelBranch) item.voxelGeometry = cut(CLOD_BRANCH_VOXEL);
				field.items.push_back(item);
			}
		}
		return field;
	};
	const auto itemCenter = [](const ClusterLODMergeItem& item) { return DirectX::XMFLOAT3(item.partToHierarchy._41, item.partToHierarchy._42, item.partToHierarchy._43); };

	ClusterLODMergeSettings base;
	base.voxelRaysPerCell = 12u; // which cells there are is no matter here
	base.fanout = 4;
	base.nodeTriangleBudget = 1024;
	base.materialSlotCount = 2;
	base.externalParts = { DescribeClusterLODExternalPart(*parts[0]), DescribeClusterLODExternalPart(*parts[1]) };
	base.paletteParts = { 0u, 1u };
	base.voxelMergeBytes = 64.0f; // nodes over few small parts, some with several sets
	std::map<std::string, bool> brokenRules; // CheckPartFile
	std::vector<std::shared_ptr<const CLodMeshAsset>> merged;
	std::vector<std::vector<std::pair<DirectX::XMFLOAT3, float>>> mergedItems; // center and scale
	struct EntryCase { const char* name; bool forked; float cap, fraction; size_t minCuts; bool oneMaterial = false; };
	const float inf = std::numeric_limits<float>::infinity();
	for (const EntryCase& test : { EntryCase{ "one part", false, inf, 0.05f, 1u }, EntryCase{ "one part, capped", false, 0.2f, 0.05f, 3u },
			 EntryCase{ "forked", true, inf, 0.05f, 1u }, EntryCase{ "forked, capped", true, 0.4f, 0.05f, 4u }, EntryCase{ "from the coarsest", true, inf, inf, 1u },
			 EntryCase{ "forked, slots of one material", true, inf, 0.05f, 1u, true } }) {
		ClusterLODMergeSettings settings = base;
		settings.maxNodeError = test.cap;
		settings.entryErrorRadiusFraction = test.fraction;
		const std::vector<uint32_t> oneMaterial(settings.materialSlotCount, 7u);
		if (test.oneMaterial) settings.slotMaterials = oneMaterial;
		const Field field = makeField(settings, test.forked, 0.0f);
		size_t triangleCuts = 0, belowTop = 0;
		for (const auto& [key, geometry] : field.cuts) {
			if (std::get<1>(key) != CLOD_BRANCH_TRIANGLE) continue;
			++triangleCuts;
			belowTop += std::get<2>(key) < infos[std::get<0>(key)].cutErrors.back() ? 1u : 0u;
		}
		CHECK(triangleCuts >= test.minCuts);
		CHECK(std::isfinite(test.fraction) ? belowTop != 0u : belowTop == 0u);
		for (const ClusterLODMergeItem& item : field.items) {
			const float scale = item.partToHierarchy._11;
			const float error = field.geometries[item.geometry].error * scale;
			CHECK(!std::isfinite(test.fraction) || error <= test.fraction * scale * infos[item.part].radius * 1.0001f);
			CHECK(!std::isfinite(test.cap) || error <= 0.5f * test.cap * 1.0001f);
		}
		ClusterLODMergeStats stats{};
		const ClusterLODPrebuildArtifacts built = BuildClusterLODMergeHierarchy(field.geometries, field.items, settings, &stats);
		std::fprintf(stdout, "  %s: %zu triangle cuts (%zu below the top), %llu input triangles, %u nodes, %u top nodes, %u top portals, %u voxel nodes, %u folded\n", test.name,
			triangleCuts, belowTop, static_cast<unsigned long long>(stats.inputTriangles), stats.nodes, stats.topNodes, stats.topPortals, stats.voxelNodes, stats.foldedItems);
		CHECK(stats.nodes != 0u && (!test.forked || stats.voxelNodes != 0u));

		const std::string key = std::string("test-merged:entry ") + test.name;
		CHECK(CLodCache::SaveMergedMesh(key, built.prebuiltData, built.cacheBuildData.AsPayload()));
		auto loaded = CLodCache::TryLoadMergedMesh(key);
		CHECK(loaded.has_value());
		if (!loaded) continue;
		const ClusterLODPrebuiltData data = loaded->prebuiltData;
		CheckPartFile(*loaded, brokenRules);
		const auto mesh = std::make_shared<const CLodMeshAsset>(std::move(loaded->prebuiltData));
		const auto openPart = [&](uint32_t portal, uint32_t branch, float maxError) {
			return std::make_shared<const ClusterLODMergeCut>(ExtractClusterLODMergeCut(*parts[portal], branch, maxError, {}));
		};
		uint32_t opened = 0, closed = 0;
		for (float error = 0.002f; error < 40.0f; error *= 1.7f) {
			for (const uint32_t branch : { CLOD_BRANCH_TRIANGLE, CLOD_BRANCH_VOXEL }) {
				if (branch == CLOD_BRANCH_VOXEL && !test.forked) continue;
				for (const uint32_t drawers : Drawers(data, branch, error)) CHECK(drawers == 1u);
			}
			// The geometry itself: one closed surface round each item's centre while the error is small against the item.
			const ClusterLODMergeCut cut = ExtractClusterLODMergeCut(*mesh, CLOD_BRANCH_TRIANGLE, error, openPart);
			CHECK(cut.valid && cut.geometry.error <= error * 1.0001f);
			for (const ClusterLODMergeItem& item : field.items) {
				const float scale = item.partToHierarchy._11;
				const double winding = Winding(cut.geometry, itemCenter(item));
				if (error < 0.1f * scale) CHECK(std::abs(winding - 1.0) < 0.01);
				else CHECK(winding < 1.01);
			}
			for (const auto& [group, instance] : CLodPartView(data).GroupPortals()) (data.groups[group].bounds.error > error ? opened : closed) += 1u;
		}
		CHECK(opened != 0u && closed != 0u);
		// Nodes draw a material with the first slot that has it; portals keep the slots of their parts.
		std::set<uint32_t> voxelSlots;
		for (const ClusterLODGroup& group : data.groups) {
			if ((group.flags & CLOD_GROUP_FLAG_IS_VOXEL) != 0u) voxelSlots.insert(group.flags >> CLOD_GROUP_VOXEL_MATERIAL_SLOT_SHIFT);
		}
		const ClusterLODMergeCut coarsest = ExtractClusterLODMergeCut(*mesh, CLOD_BRANCH_TRIANGLE, inf, openPart);
		const std::set<uint16_t> slots(coarsest.geometry.triangleSlots.begin(), coarsest.geometry.triangleSlots.end());
		if (test.forked) { // two parts with a slot each, and the second has the voxels
			CHECK(voxelSlots.size() == 1u && voxelSlots.contains(0u) == test.oneMaterial);
			CHECK(slots.size() == (test.oneMaterial ? 1u : 2u));
			CHECK((std::set<uint32_t>(data.assemblyTransformMaterialBases.begin(), data.assemblyTransformMaterialBases.end()).size() == 2u));
		}
		// A portal closes only at an error over its item's entry level, so the part is never coarser than the merge when it opens.
		for (const auto& [groupIndex, instance] : CLodPartView(data).GroupPortals()) {
			const ClusterLODGroup& group = data.groups[groupIndex];
			const ClusterLODAssemblyTransform& t = data.assemblyTransforms[data.assemblyInstances[instance].transformIndex];
			const auto item = std::ranges::find_if(field.items, [&](const ClusterLODMergeItem& i) { return std::abs(i.partToHierarchy._41 - t.row0.w) < 1e-3f && std::abs(i.partToHierarchy._43 - t.row2.w) < 1e-3f; });
			CHECK(item != field.items.end());
			if (item == field.items.end()) continue;
			const uint32_t geometry = Branches(group) == CLOD_BRANCH_VOXEL && item->voxelGeometry != UINT32_MAX ? item->voxelGeometry : item->geometry;
			CHECK(group.bounds.error > field.geometries[geometry].error * item->partToHierarchy._11);
			// A node of voxels has the portals under it enter at the coarsest cut that is under its own error.
			const float entry = data.portalEntryErrors[instance];
			CHECK(Branches(group) == CLOD_BRANCH_VOXEL ? entry >= field.geometries[geometry].error && entry * item->partToHierarchy._11 < group.bounds.error
				: entry == field.geometries[geometry].error);
		}
		merged.push_back(mesh);
		auto& placed = mergedItems.emplace_back();
		for (const ClusterLODMergeItem& item : field.items) placed.emplace_back(itemCenter(item), item.partToHierarchy._11);
	}
	CHECK(merged.size() == 6u);
	for (const auto& [rule, broken] : brokenRules) {
		if (!broken) std::fprintf(stderr, "no part of the test can break '%s'\n", rule.c_str());
		CHECK(broken);
	}
	if (merged.size() != 6u) return;

	// A merged mesh embedded in another enters at a cut too: through its nodes, its portals and theirs.
	const std::vector<size_t> members{ 1u, 2u }; // the capped one part field, with top portals or several top nodes, and the forked one
	const float placement[2] = { 0.0f, 400.0f }, size[2] = { 1.0f, 2.0f };
	std::vector<ClusterLODMergeEmbeddedMesh> embedded(2);
	ClusterLODMergeSettings settings = base;
	settings.materialSlotCount = 1u;
	settings.externalParts.clear();
	settings.paletteParts.clear();
	settings.entryErrorRadiusFraction = 0.001f;
	std::vector<ClusterLODMergeGeometry> geometries;
	std::vector<ClusterLODMergeItem> items(2);
	for (uint32_t i = 0; i < 2u; ++i) {
		const CLodMeshAsset& mesh = *merged[members[i]];
		std::string reason;
		CHECK(LoadClusterLODMergeEmbeddedMesh(mesh.CacheSource(), embedded[i], &reason));
		const ClusterLODMergePartInfo info = DescribeClusterLODMergePart(mesh, false);
		CHECK(info.valid);
		ClusterLODMergeItem& item = items[i];
		item.geometry = item.embeddedMesh = i;
		item.partNode = info.topNode;
		item.partTraversalDepth = info.traversalDepth;
		item.partLodSphere = info.lodSphere;
		DirectX::XMStoreFloat4x4(&item.partToHierarchy, DirectX::XMMatrixScaling(size[i], size[i], size[i]) * DirectX::XMMatrixTranslation(placement[i], 0.0f, 0.0f));
		const float entry = ClusterLODMergeEntryError(settings, info.radius, item.partToHierarchy);
		CHECK(entry < info.cutErrors.back());
		const ClusterLODMergeCut cut = ExtractClusterLODMergeCut(mesh, CLOD_BRANCH_TRIANGLE, entry, [&](uint32_t portal, uint32_t branch, float maxError) {
			return std::make_shared<const ClusterLODMergeCut>(ExtractClusterLODMergeCut(*parts[portal], branch, maxError, {}));
		});
		CHECK(cut.valid && cut.geometry.error <= entry);
		std::set<uint16_t> slots(cut.geometry.triangleSlots.begin(), cut.geometry.triangleSlots.end());
		CHECK(slots.size() == (i == 0u ? 1u : 2u));
		for (const auto& [center, scale] : mergedItems[members[i]]) CHECK(std::abs(Winding(cut.geometry, center) - 1.0) < 0.01);
		geometries.push_back(cut.geometry);
	}
	settings.embeddedMeshes = embedded;
	ClusterLODMergeStats stats{};
	const ClusterLODPrebuildArtifacts built = BuildClusterLODMergeHierarchy(geometries, items, settings, &stats);
	CHECK(stats.embeddedItems == 2u);
	const std::string key = "test-merged:entry nested";
	CHECK(CLodCache::SaveMergedMesh(key, built.prebuiltData, built.cacheBuildData.AsPayload()));
	auto loaded = CLodCache::TryLoadMergedMesh(key);
	CHECK(loaded.has_value());
	if (!loaded) return;
	const std::vector<ClusterLODExternalPart> table = loaded->prebuiltData.externalParts;
	const ClusterLODPrebuiltData rootData = loaded->prebuiltData;
	const CLodMeshAsset root(std::move(loaded->prebuiltData));
	const auto openPart = [&](uint32_t portal, uint32_t branch, float maxError) -> std::shared_ptr<const ClusterLODMergeCut> {
		for (const auto& part : parts) {
			if (ClusterLODExternalPartMismatch(table[portal], *part).empty()) return std::make_shared<const ClusterLODMergeCut>(ExtractClusterLODMergeCut(*part, branch, maxError, {}));
		}
		return nullptr;
	};
	for (float error = 0.005f; error < 10.0f; error *= 2.0f) {
		for (const uint32_t branch : { CLOD_BRANCH_TRIANGLE, CLOD_BRANCH_VOXEL }) {
			const std::vector<uint32_t> drawers = Drawers(rootData, branch, error);
			CHECK(!drawers.empty());
			for (const uint32_t count : drawers) CHECK(count == 1u);
		}
		const ClusterLODMergeCut cut = ExtractClusterLODMergeCut(root, CLOD_BRANCH_TRIANGLE, error, openPart);
		CHECK(cut.valid);
		for (uint32_t i = 0; i < 2u; ++i) {
			for (const auto& [center, scale] : mergedItems[members[i]]) {
				const DirectX::XMFLOAT3 point{ center.x * size[i] + placement[i], center.y * size[i], center.z * size[i] };
				const double winding = Winding(cut.geometry, point);
				if (error < 0.1f * scale * size[i]) CHECK(std::abs(winding - 1.0) < 0.01);
				// A coarse surface has gaps, which move the number by a little; an item drawn twice moves it by 1.
				else CHECK(winding < 1.5);
			}
		}
	}
}
}

// What a loop's body throws comes out of the loop, also of loops inside loops, on whatever threads: a build that runs out of memory says so.
// Not covered: ParallelForImpl keeps exceptions out of TBB because nested loops crashed in an import when TBB cancelled them. This test passes either way, also
// with several threads and several exceptions at once.
void TestFailureInLoops()
{
	uint32_t caught = 0;
	for (int round = 0; round < 200; ++round) {
		try {
			org::clod::ParallelFor("outer", 32, [&](size_t i) {
				org::clod::ParallelFor("middle", 32, [&](size_t j) {
					std::vector<float> values(4096, static_cast<float>(j));
					org::clod::ParallelFor("inner", 32, [&](size_t k) {
						values[k] = std::sqrt(static_cast<float>(i * k));
						if (round % 32 == static_cast<int>(i) && k == j) throw std::runtime_error("out of something");
					});
				});
			});
		} catch (const std::runtime_error&) {
			++caught;
		}
	}
	CHECK(caught == 200u);
}

// With a word: only the cases that have it in their name. --test <name>: that case, as ctest runs them, each in a process of its own.
// --list <names with commas between them>: fails when those are not all the cases there are (MergeHierarchyTests.List, CMakeLists.txt).
int main(int argc, char** argv)
{
	const std::string option = argc == 3 ? argv[1] : "", word = argc == 2 ? argv[1] : "";
	if (argc > 3 || (argc == 3 && option != "--test" && option != "--list")) {
		std::fprintf(stderr, "usage: MergeHierarchyTests [<word> | --test <name> | --list <names>]\n");
		return 2;
	}
	std::set<std::string> names; // of the cases there are
	uint32_t ran = 0u;
	// The merged-mesh cache case writes a cache: keep it out of the real one.
	const std::filesystem::path cacheRoot = std::filesystem::temp_directory_path() / ("sarp_merge_hierarchy_tests_" + std::to_string(_getpid())); // another build may run this at the same time
	std::error_code ec;
	std::filesystem::remove_all(cacheRoot, ec);
	_putenv_s("SARP_CACHE_ROOT", cacheRoot.string().c_str());
	_putenv_s("ORGCLOD_CACHE_PACK", "0");
	_putenv_s("ORGCLOD_VALIDATE_SAVES", "1");
	br::TaskSchedulerManager::GetInstance().Initialize();
	const auto run = [&](const char* name, const auto& test) {
		names.insert(name);
		if (option == "--list" || (option == "--test" && std::string(argv[2]) != name) || std::strstr(name, word.c_str()) == nullptr) return;
		++ran;
		const auto start = std::chrono::steady_clock::now();
		test();
		std::fprintf(stdout, "%s: %.1f s\n", name, std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
		std::fflush(stdout);
	};
	try {
		run("TestFailureInLoops", [] { TestFailureInLoops(); });
		run("TestMergedMeshCache", [] { TestMergedMeshCache(); });
		run("TestEmbedding", [] { TestEmbedding(); });
		run("TestEntryLevels", [] { TestEntryLevels(); });
		run("TestAssembly", [] { TestAssembly("rigid", false, 0u); });
		run("TestAssembly", [] { TestAssembly("forked", true, 0u); });
		run("TestAssembly", [] { TestAssembly("some skinned", false, 7u); });
		run("TestAssembly", [] { TestAssembly("skinned", true, 1u); });
		run("TestAssemblyEntry", [] { TestAssemblyEntry(); });
		run("TestJoinedMesh", [] { TestJoinedMesh("rigid", false); });
		run("TestJoinedMesh", [] { TestJoinedMesh("skinned", true); });
		run("TestAssemblyPalette", [] { TestAssemblyPalette(); });
		run("TestMergedBones", [] { TestMergedBones("triangles", org::clod::ClusterLODVoxelForkMode::Off); });
		run("TestMergedBones", [] { TestMergedBones("voxels", org::clod::ClusterLODVoxelForkMode::Forced); });
		run("TestMergedBonesOfTwoSkeletons", [] { TestMergedBonesOfTwoSkeletons("triangles", org::clod::ClusterLODVoxelForkMode::Off); });
		run("TestMergedBonesOfTwoSkeletons", [] { TestMergedBonesOfTwoSkeletons("voxels", org::clod::ClusterLODVoxelForkMode::Forced); });
		run("TestMergedUvSets", [] { TestMergedUvSets(); });
		run("TestLinkPages", [] { TestLinkPages(); });
		run("TestVoxelLevels", [] { TestVoxelLevels(); });
		run("TestVoxelMergeCost", [] { TestVoxelMergeCost(); });
		run("TestVoxelsWait", [] { TestVoxelsWait(); });
		run("TestClusterBones", [] { TestClusterBones(); });
		run("TestPlacesOnce", [] { TestPlacesOnce(); });
		run("TestThinnedFoliage", [] { TestThinnedFoliage(); });
		run("TestThinSolids", [] { TestThinSolids(); });
		run("TestHierarchy", [] { TestHierarchy({ "uncapped", 8, 6, 0.02f, 0.03f, std::numeric_limits<float>::infinity() }); });
		run("TestHierarchy", [] { TestHierarchy({ "capped", 8, 6, 0.02f, 0.03f, 1.0f }); });
		run("TestHierarchy", [] { TestHierarchy({ "exact", 2, 1, 0.0f, 0.0f, std::numeric_limits<float>::infinity() }); });
		run("TestHierarchy", [] { TestHierarchy({ "voxel items", 8, 6, 0.02f, 0.03f, std::numeric_limits<float>::infinity(), true }); });
		run("TestHierarchy", [] { TestHierarchy({ "voxel items, capped", 8, 6, 0.02f, 0.03f, 1.0f, true }); });
		run("TestHierarchy", [] { TestHierarchy({ "one surface", 8, 6, 0.02f, 0.03f, std::numeric_limits<float>::infinity(), false, true }); });
		run("TestHierarchy", [] { TestHierarchy({ "one surface, capped", 8, 6, 0.02f, 0.03f, 1.0f, false, true }); });
	} catch (const std::exception& e) {
		std::fprintf(stderr, "exception: %s\n", e.what());
		br::TaskSchedulerManager::GetInstance().Cleanup();
		return 1;
	}
	br::TaskSchedulerManager::GetInstance().Cleanup();
	std::filesystem::remove_all(cacheRoot, ec);
	if (option == "--list") {
		std::set<std::string> listed;
		std::stringstream list(argv[2]);
		for (std::string name; std::getline(list, name, ',');) listed.insert(name);
		for (const std::string& name : names) if (!listed.contains(name)) std::fprintf(stderr, "%s is not registered with ctest (BasicRenderer/CMakeLists.txt)\n", name.c_str());
		for (const std::string& name : listed) if (!names.contains(name)) std::fprintf(stderr, "ctest runs %s, which is no case\n", name.c_str());
		return listed == names ? 0 : 1;
	}
	if (ran == 0u) {
		std::fprintf(stderr, "no such case\n");
		return 1;
	}
	if (g_failures != 0) {
		std::fprintf(stderr, "%d check(s) failed\n", g_failures);
		return 1;
	}
	std::fprintf(stdout, "MergeHierarchyTests passed\n");
	return 0;
}
