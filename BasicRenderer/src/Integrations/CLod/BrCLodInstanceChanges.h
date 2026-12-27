#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <DirectXMath.h>
#include <flecs.h>

#include <ORGVirtualShadowMaps/VsmTypes.h>

#include "BasicRenderer/Extensions/VirtualGeometry/CLodInstances.h"
#include "BasicRenderer/Scene/RendererComponents.h"
#include "Integrations/Materials/Programs/BrMaterialShapes.h"

// BasicRenderer's side of CLod's per-frame instance changes (CLodInstances.h): its entities tagged
// Components::RenderTransformUpdated, as virtual shadow invalidation read them before the contract.
//
// A frame binds the scene's published object buffers (PublishedObjectBufferState), whose instance transform version can trail the
// scene sync's writes by a few frames, idle included. MovedObjectUploadPass copies the newer rows of moved objects over that
// version, but an object that is new still waits for its draw records. So a change is reported against the published version:
// moved every frame from the write until the frame's version holds the object's last write (its convergence upload, which
// makes the previous transform the current one), then settled once. Settled any earlier, a caster not drawn yet would have its
// pages cached in the static layer without its shadow.
//
// An object whose material changes its shape where it stands (BrMaterialShapes.h) is reported the same way: moved in every frame
// that material time moved, for a shape that follows time, and from the change until the frame binds the material storage that
// holds it, for a value or an edit; then settled once. Finding the objects of a material reads every drawn object, so it is done
// only while there is such a material, and again only when the drawn objects changed. Objects the scene keeps outside the ECS
// world (SARP's static placements) are not found.
//
// Those objects do not move, but they arrive and leave in bulk (NoteStaticCasters). Their bounds go to the shadow map's invalidation
// queue once, in the first frame whose published state has the change: whose draw set lacks what left, and also whose active lists
// name what arrived. Before that frame a page redrawn for it would be cached without the change.
//
// An object that stops casting (removed, its meshes replaced, deactivated or kept out of the shadow pass) has no draw records CLod
// could read its bounds from, so its last world bounds go to the shadow map's invalidation queue instead: every frame until the
// frame's published draw set lacks it, since until then the culling still draws it into the pages, and once in that frame.
namespace br::render {

	class BrCLodInstanceChanges final : public org::clod::ICLodInstanceChanges {
	public:
		using Query = flecs::query<const Components::ObjectDrawInfo>;

		// Active entities whose render transform changed this frame and that are not kept out of the shadow pass. Builds on
		// the ECS world, so it needs the render thread.
		static std::shared_ptr<Query> MakeMovedShadowCasterQuery();

		// A write sequence of ObjectManager's after the frame's scene sync: the instance transform journal's, or the draw set's.
		using WriteSequence = std::function<std::uint64_t()>;

		// Where the bounds of objects that stopped casting go, and the draw set's write sequence (ObjectManager's draw record
		// visibility). Without a queue they are not tracked.
		struct Departures {
			std::shared_ptr<org::vsm::InvalidationQueue> invalidations;
			WriteSequence drawSetSequence;
		};

		// query is made once on the render thread. Null makes one here, which needs the render thread. Without a write
		// sequence nothing is tracked: the frame's tags are reported as they stand (moved, then settled the frame after).
		// Without shapes, no material changes a shape.
		explicit BrCLodInstanceChanges(std::shared_ptr<Query> query, WriteSequence writeSequence = {},
			std::shared_ptr<BrMaterialShapes> shapes = {}, Departures departures = {});
		// On the render thread, before the ECS world goes.
		~BrCLodInstanceChanges() override;
		BrCLodInstanceChanges(const BrCLodInstanceChanges&) = delete;
		BrCLodInstanceChanges& operator=(const BrCLodInstanceChanges&) = delete;

		struct MaterialFrame {
			bool timeMoved = false;                     // materials' `time` differs from the last frame's
			std::optional<std::uint64_t> publishedRoot; // the module publications' root the frame binds; none: every post counts as seen
		};

		// Once per frame on the render thread, after the scene sync and before the frame graph updates: the instance transform
		// write sequence the frame's published object buffers hold, or none when the frame binds no published version (then
		// every write counts as seen). publishedDrawSet is the same for the draw set the frame culls. Fixes what
		// ForEachMovedShadowCaster reports this frame, and enqueues the bounds of the objects that stopped casting.
		// publishedLists: the active lists the frame culls; none while no list is published, so nothing that arrived is drawn.
		struct PublishedLists {
			std::uint64_t revision; // of their indirect root (IndirectCommandBufferManager::ActiveListRevision)
			bool complete;          // false: culling stops before the end of a list
		};
		void BeginFrame(std::optional<std::uint64_t> publishedWriteSequence, const MaterialFrame& materials,
			std::optional<std::uint64_t> publishedDrawSet = std::nullopt, std::optional<PublishedLists> publishedLists = std::nullopt);

		// Shadow casters outside the ECS world that arrived or left together, as world spheres (xyz centre, w radius): their bounds are
		// invalidated in the first frame whose draw set is at or past drawSetSequence and, for arrivals, whose lists are at or past
		// listRevision. 0 for casters that left. Any thread.
		void NoteStaticCasters(std::vector<DirectX::XMFLOAT4> spheres, std::uint64_t drawSetSequence, std::uint64_t listRevision);

		// The most spheres one frame's static changes invalidate with, and one change keeps: more are merged into larger ones.
		static constexpr std::size_t kMaxStaticSpheres = 256;
		// Changes waiting for their frame; past this the newest two become one, which waits for the later of their versions.
		static constexpr std::size_t kMaxStaticChanges = 64;
		// Arrivals of more casters than this are a load. While more of it is on the way it is held back, up to this many frames, so
		// that a load does not redraw the same pages at each of its publications.
		static constexpr std::size_t kLoadSpheres = 4096;
		static constexpr std::uint32_t kMaxLoadHoldFrames = 60;

		void ForEachMovedShadowCaster(const std::function<void(const org::clod::CLodInstanceChange&)>& visit) const override;

	private:
		struct Report {
			flecs::entity_t entity = 0;
			std::uint32_t flags = 0;
			float boundsPadding = 0.0f;
		};
		using ObjectQuery = flecs::query<const Components::ObjectDrawInfo, const Components::MeshInstances>;
		struct Departed {
			org::vsm::InvalidationBounds bounds;
			std::uint64_t drawSetSequence = 0; // the first that lacks the object
		};

		struct StaticChange {
			std::vector<DirectX::XMFLOAT4> spheres;
			std::uint64_t drawSetSequence = 0; // the first draw set that has the change
			std::uint64_t listRevision = 0;    // the first lists that have the arrivals; 0: none arrived
			bool load = false;
		};
		void EnqueueStaticChanges(std::optional<std::uint64_t> publishedDrawSet, const std::optional<PublishedLists>& publishedLists);

		void ObserveDepartures();
		// Notes the world bounds the entity's meshes were last drawn with.
		void NoteDeparted(flecs::entity entity);
		void EnqueueDepartures(std::optional<std::uint64_t> publishedDrawSet);

		// The materials' part of BeginFrame: adds each object whose shape moves (true) or settles (false) to `moved`; an object that
		// also moves stays moved.
		void NoteShapes(const MaterialFrame& materials, std::unordered_map<flecs::entity_t, bool>& moved);
		// Finds the objects of m_trackedMaterials and m_trackedObjects, when those grew or the drawn objects changed.
		void FindShapedObjects();
		float BoundsPadding(flecs::entity entity) const;

		std::shared_ptr<Query> m_query;
		WriteSequence m_writeSequence;
		mutable std::mutex m_mutex;
		// Objects written and not yet reported settled, with the write sequence of their last write.
		std::unordered_map<flecs::entity_t, std::uint64_t> m_pending;
		std::vector<Report> m_reports;

		Departures m_departures;
		std::vector<flecs::observer> m_departureObservers;
		std::vector<org::vsm::InvalidationBounds> m_departedNow; // since the last BeginFrame
		std::vector<Departed> m_departed;                        // the published draw set may still hold them

		// Apart from m_mutex, which BeginFrame holds while it reads the ECS world: importing threads must not wait for that.
		std::mutex m_staticMutex;
		std::vector<StaticChange> m_staticChanges;
		std::uint32_t m_loadHoldFrames = 0;

		std::shared_ptr<BrMaterialShapes> m_shapes;
		BrMaterialShapes::State m_shapeState;
		std::unique_ptr<ObjectQuery> m_objects; // made when a material first needs it
		std::unordered_set<std::uint32_t> m_trackedMaterials;
		std::unordered_set<std::uint64_t> m_trackedObjects; // by stable scene id
		bool m_trackedGrew = false;
		std::unordered_map<std::uint32_t, std::vector<flecs::entity_t>> m_materialObjects;
		std::unordered_map<std::uint64_t, flecs::entity_t> m_objectsById;
		std::unordered_set<flecs::entity_t> m_timed;                        // reported moved last frame for time
		std::unordered_map<flecs::entity_t, std::uint64_t> m_pendingShapes; // not yet reported settled, with the root that holds the change
	};

} // namespace br::render
