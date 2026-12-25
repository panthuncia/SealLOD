#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <flecs.h>

#include "BasicRenderer/Extensions/VirtualGeometry/CLodInstances.h"
#include "BasicRenderer/Scene/RendererComponents.h"
#include "Integrations/Materials/Programs/BrMaterialShapes.h"

// BasicRenderer's side of CLod's per-frame instance changes (CLodInstances.h): its entities tagged
// Components::RenderTransformUpdated, as virtual shadow invalidation read them before the contract.
//
// The GPU does not read the transforms the scene sync just wrote. A frame binds the scene's published object buffers
// (PublishedObjectBufferState), whose instance transform version can trail the writes by a few frames, idle included.
// CLod invalidates shadow pages under the bounds the GPU reads, so a change is reported against the published version:
// moved every frame from the write until the frame's version holds the object's last write (its convergence upload, which
// makes the previous transform the current one), then settled once. Reported settled while the GPU still had the old
// transform, the caster's new pages were never invalidated and the static layer kept them without its shadow.
//
// An object whose material changes its shape where it stands (BrMaterialShapes.h) is reported the same way: moved in every frame
// that material time moved, for a shape that follows time, and from the change until the frame binds the material storage that
// holds it, for a value or an edit; then settled once. Finding the objects of a material reads every drawn object, so it is done
// only while there is such a material, and again only when the drawn objects changed. Objects the scene keeps outside the ECS
// world (SARP's static placements) are not found.
namespace br::render {

	class BrCLodInstanceChanges final : public org::clod::ICLodInstanceChanges {
	public:
		using Query = flecs::query<const Components::ObjectDrawInfo>;

		// Active entities whose render transform changed this frame and that are not kept out of the shadow pass. Builds on
		// the ECS world, so it needs the render thread.
		static std::shared_ptr<Query> MakeMovedShadowCasterQuery();

		// The instance transform journal's write sequence after the frame's scene sync (ObjectManager).
		using WriteSequence = std::function<std::uint64_t()>;

		// query is made once on the render thread. Null makes one here, which needs the render thread. Without a write
		// sequence nothing is tracked: the frame's tags are reported as they stand (moved, then settled the frame after).
		// Without shapes, no material changes a shape.
		explicit BrCLodInstanceChanges(std::shared_ptr<Query> query, WriteSequence writeSequence = {},
			std::shared_ptr<BrMaterialShapes> shapes = {});

		struct MaterialFrame {
			bool timeMoved = false;                     // materials' `time` differs from the last frame's
			std::optional<std::uint64_t> publishedRoot; // the module publications' root the frame binds; none: every post counts as seen
		};

		// Once per frame on the render thread, after the scene sync and before the frame graph updates: the instance transform
		// write sequence the frame's published object buffers hold, or none when the frame binds no published version (then
		// every write counts as seen). Fixes what ForEachMovedShadowCaster reports this frame.
		void BeginFrame(std::optional<std::uint64_t> publishedWriteSequence, const MaterialFrame& materials);

		void ForEachMovedShadowCaster(const std::function<void(const org::clod::CLodInstanceChange&)>& visit) const override;

	private:
		struct Report {
			flecs::entity_t entity = 0;
			std::uint32_t flags = 0;
			float boundsPadding = 0.0f;
		};
		using ObjectQuery = flecs::query<const Components::ObjectDrawInfo, const Components::MeshInstances>;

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
