// Shadow casters outside the ECS world (static placements) that arrive or leave must have the shadow pages under them invalidated once,
// in the first frame whose published state has the change. Drives BrCLodInstanceChanges as the renderer does: NoteStaticCasters from
// the thread that made the change, BeginFrame once per frame with what the frame culls. The bounds arrive on the VSM's
// InvalidationQueue.
// Returns 0 pass, 1 bug, 2 broken control or setup.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <memory>
#include <optional>
#include <vector>

#include <DirectXMath.h>

#include <BasicRenderer/StaticImport/Advanced/StaticImportIdentity.h>
#include <ORGVirtualShadowMaps/VsmTypes.h>

#include "Integrations/CLod/BrCLodInstanceChanges.h"
#include "Scene/ECS/RendererECSManager.h"

namespace {

using Changes = br::render::BrCLodInstanceChanges;
using DirectX::XMFLOAT4;
using Bounds = std::vector<org::vsm::InvalidationBounds>;
constexpr auto kNoLists = std::optional<Changes::PublishedLists>{};

int g_bugs = 0;

void Expect(bool holds, const char* what) {
	if (holds) return;
	std::printf("BUG: expected %s\n", what);
	++g_bugs;
}

struct Rig {
	std::shared_ptr<org::vsm::InvalidationQueue> queue = std::make_shared<org::vsm::InvalidationQueue>();
	Changes changes{ Changes::MakeMovedShadowCasterQuery(), [] { return std::uint64_t{ 1 }; }, {}, { queue, [] { return std::uint64_t{ 1 }; } } };

	// One frame that culls the given draw set and lists: what it invalidates.
	Bounds Frame(std::uint64_t drawSet, std::optional<Changes::PublishedLists> lists) {
		changes.BeginFrame(1u, Changes::MaterialFrame{}, drawSet, lists);
		auto batch = queue->Drain(0u);
		Expect(!batch.invalidateAllActiveClipmaps, "no invalidation of every page");
		return std::move(batch.bounds);
	}
};

std::optional<Changes::PublishedLists> Lists(std::uint64_t revision, bool complete = true) { return Changes::PublishedLists{ revision, complete }; }

bool Covered(const Bounds& bounds, const XMFLOAT4& sphere) {
	return std::ranges::any_of(bounds, [&](const org::vsm::InvalidationBounds& bound) {
		const double x = double(sphere.x) - bound.center[0], y = double(sphere.y) - bound.center[1], z = double(sphere.z) - bound.center[2];
		return std::sqrt(x * x + y * y + z * z) + sphere.w <= bound.radius * 1.00001 && bound.clipmapMask == 0xFFFFFFFFu;
	});
}

bool AllCovered(const Bounds& bounds, const std::vector<XMFLOAT4>& spheres) {
	return std::ranges::all_of(spheres, [&](const XMFLOAT4& sphere) { return Covered(bounds, sphere); });
}

// Placements on a grid, 100 apart.
std::vector<XMFLOAT4> Placements(std::uint32_t count, float x) {
	std::vector<XMFLOAT4> spheres;
	for (std::uint32_t i = 0; i < count; ++i)
		spheres.push_back({ x + 100.0f * static_cast<float>(i % 100u), 100.0f * static_cast<float>(i / 100u), static_cast<float>(i % 7u), 5.0f + static_cast<float>(i % 3u) });
	return spheres;
}

// A cell imported in several parts leaves as one: what each part registered must be in the merged removal, or it is never freed.
void RemovalOfParts() {
	const auto part = [](std::uint32_t id) {
		br::render::StaticObjectRemovalPayload payload;
		payload.drawInfoCount = 1;
		payload.drawRecordIndices = { id };
		payload.skinnedAssemblyPlacementIndices = { id };
		payload.shadowSpheres = { XMFLOAT4{ float(id), 0.0f, 0.0f, 1.0f } };
		return payload;
	};
	br::render::StaticObjectRemovalPayload merged;
	for (std::uint32_t id = 0; id < 3; ++id) {
		auto payload = part(id);
		br::staticimport::AppendStaticObjectRemovalPayload(merged, payload);
	}
	const std::vector<std::uint32_t> all{ 0, 1, 2 };
	Expect(merged.drawRecordIndices == all, "the draw records of every part");
	Expect(merged.skinnedAssemblyPlacementIndices == all, "the wind placements of every part");
	Expect(merged.shadowSpheres.size() == 3, "the shadow bounds of every part");
}

void Departure() {
	Rig rig;
	const XMFLOAT4 tree{ 10.0f, 20.0f, 30.0f, 4.0f };
	rig.changes.NoteStaticCasters({ tree }, 5u, 0u);
	Expect(rig.Frame(4u, Lists(9u)).empty(), "nothing invalidated while the frame's draw set still has what left");
	const Bounds gone = rig.Frame(5u, kNoLists);
	Expect(gone.size() == 1u && Covered(gone, tree), "the bounds of what left invalidated in the first frame that lacks it");
	Expect(rig.Frame(5u, Lists(9u)).empty() && rig.Frame(6u, Lists(10u)).empty(), "nothing more in the frames after");
}

void Arrival() {
	Rig rig;
	const XMFLOAT4 tree{ 10.0f, 20.0f, 30.0f, 4.0f };
	rig.changes.NoteStaticCasters({ tree }, 6u, 3u);
	Expect(rig.Frame(6u, kNoLists).empty(), "an arrival to wait while no list is published");
	Expect(rig.Frame(6u, Lists(2u)).empty(), "an arrival to wait for the lists that name it");
	Expect(rig.Frame(5u, Lists(3u)).empty(), "an arrival to wait for its draw set");
	const Bounds drawn = rig.Frame(6u, Lists(3u));
	Expect(drawn.size() == 1u && Covered(drawn, tree), "an arrival's bounds invalidated in the first frame that draws it");
	Expect(rig.Frame(6u, Lists(4u)).empty(), "nothing more in the frame after");

	// Culling stops before the end of a list: the arrival may be drawn only with later lists.
	rig.changes.NoteStaticCasters({ tree }, 6u, 5u);
	Expect(Covered(rig.Frame(6u, Lists(5u, false)), tree), "an arrival in clamped lists invalidated");
	Expect(rig.Frame(6u, Lists(5u, false)).empty(), "nothing more while the lists stay the same");
	Expect(Covered(rig.Frame(6u, Lists(6u)), tree), "the arrival invalidated again with the next lists");
	Expect(rig.Frame(6u, Lists(7u)).empty(), "nothing more once the lists are complete");
}

void Merging() {
	Rig rig;
	const auto placements = Placements(10000u, 0.0f);
	rig.changes.NoteStaticCasters(placements, 2u, 0u);
	const Bounds merged = rig.Frame(2u, kNoLists);
	std::printf("10000 placements that left: %zu bounds\n", merged.size());
	Expect(!merged.empty() && merged.size() <= Changes::kMaxStaticSpheres, "a bounded number of bounds");
	Expect(AllCovered(merged, placements), "the merged bounds to contain every placement");
	Expect(!Covered(merged, { 5000.0f, -5000.0f, 0.0f, 1.0f }), "the merged bounds not to reach far beyond the placements");
}

void ManyChanges() {
	Rig rig;
	constexpr std::uint32_t kCount = 200u;
	std::vector<XMFLOAT4> spheres;
	for (std::uint32_t i = 1; i <= kCount; ++i) {
		spheres.push_back({ 1000.0f * static_cast<float>(i), 0.0f, 0.0f, 3.0f });
		rig.changes.NoteStaticCasters({ spheres.back() }, i, 0u);
	}
	const std::uint32_t separate = static_cast<std::uint32_t>(Changes::kMaxStaticChanges) - 1u;
	const Bounds first = rig.Frame(separate, kNoLists);
	Expect(AllCovered(first, { spheres.begin(), spheres.begin() + separate }), "the oldest changes invalidated at their own versions");
	Expect(!Covered(first, spheres[separate]) && !Covered(first, spheres.back()), "the merged changes to wait for the latest of their versions");
	Expect(rig.Frame(kCount - 1u, kNoLists).empty(), "the merged changes to wait still, one version before the last");
	Expect(AllCovered(rig.Frame(kCount, kNoLists), { spheres.begin() + separate, spheres.end() }), "no change lost past the limit");
}

void Load() {
	Rig rig;
	const auto load = Placements(static_cast<std::uint32_t>(Changes::kLoadSpheres) + 1u, 0.0f);
	const XMFLOAT4 late{ -5000.0f, 0.0f, 0.0f, 3.0f }, lone{ -9000.0f, 0.0f, 0.0f, 3.0f };
	rig.changes.NoteStaticCasters(load, 10u, 10u);
	rig.changes.NoteStaticCasters({ lone }, 10u, 10u);
	rig.changes.NoteStaticCasters({ late }, 10u, 11u);
	const Bounds held = rig.Frame(10u, Lists(10u));
	Expect(held.size() == 1u && Covered(held, lone), "a load held back while more of it arrives, and other arrivals not");
	const Bounds whole = rig.Frame(10u, Lists(11u));
	Expect(AllCovered(whole, load) && Covered(whole, late), "the load invalidated with the last of its arrivals");

	rig.changes.NoteStaticCasters(load, 10u, 20u);
	rig.changes.NoteStaticCasters({ late }, 10u, 1000u);
	std::uint32_t frames = 0;
	while (frames <= Changes::kMaxLoadHoldFrames + 1u && rig.Frame(10u, Lists(20u)).empty()) ++frames;
	Expect(frames == Changes::kMaxLoadHoldFrames, "a load held back for the longest hold and no longer");
}

int Run() {
	{
		Rig rig;
		if (!rig.Frame(1u, Lists(1u)).empty() || !rig.Frame(2u, Lists(2u)).empty()) {
			std::puts("CONTROL failed: frames without changes invalidated something");
			return 2;
		}
		std::puts("CONTROL ok: frames without changes invalidate nothing");
	}
	Departure();
	Arrival();
	Merging();
	ManyChanges();
	Load();
	RemovalOfParts();
	if (g_bugs == 0) std::puts("PASS");
	return g_bugs == 0 ? 0 : 1;
}

} // namespace

int main() {
	try {
		RendererECSManager::GetInstance().Initialize();
		const int result = Run(); // its queries go before the world
		RendererECSManager::GetInstance().Cleanup();
		return result;
	} catch (const std::exception& e) {
		std::fprintf(stderr, "setup failed: %s\n", e.what());
		return 2;
	}
}
