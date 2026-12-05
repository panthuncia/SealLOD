#pragma once

#include <cstdint>
#include <functional>
#include <span>

#include "BasicRenderer/Extensions/VirtualGeometry/CLodSceneLayouts.h"

// CLod's instance table: what CLod knows about one drawn instance, and how a host tells it about instances.
//
// The GPU side of the table is the host's draw-record buffer, read through the host scene shader interface
// (shaders/host/clod_scene.hlsli, row layout CLodDrawRecord in CLodSceneLayouts.h). CLod owns the row contract (the fields,
// their meaning, and that an instance's handle is its row), not the buffer: BasicRenderer's ObjectManager allocates the rows
// and writes them directly into its versioned buffers, so no row is copied or uploaded twice. The per-view draw lists over
// the table come in through ICLodSceneSource (CLodSceneInput.h); per-frame transform changes come in through
// ICLodInstanceChanges below.
namespace clod {

	// An instance's row in the host's draw-record buffer. Visibility keys, culling and the shadow invalidation bitset all
	// name instances by it.
	using CLodInstanceHandle = uint32_t;
	inline constexpr CLodInstanceHandle kInvalidCLodInstance = 0xFFFFFFFFu;
	// No skinning slot, and no skinned assembly placement.
	inline constexpr uint32_t kCLodNoSkinSlot = 0xFFFFFFFFu;
	inline constexpr uint32_t kCLodNoAssemblyPlacement = 0xFFFFFFFFu;

	enum CLodInstanceFlags : uint32_t {
		CLodInstanceSkinned = 1u << 0,
		CLodInstanceShadowCaster = 1u << 1,
	};

	// One instance as CLod sees it. The mesh is named by its mesh template row (CLodMeshTemplate), which carries the mesh
	// record, bounds, CLod identity checks and the material palette base and count; the palette is a fact of the template,
	// shared by every instance of it, so it is not repeated here.
	struct CLodInstanceDesc {
		uint32_t meshTemplateIndex = 0;
		uint32_t transformIndex = 0;        // the instance transform row (CLodInstanceTransform)
		uint32_t clodOffsetIndex = 0;       // the mesh's CLod offsets row
		uint32_t assemblyPlacementIndex = kCLodNoAssemblyPlacement;
		uint32_t skinSlot = kCLodNoSkinSlot;  // the source skinning slot; the host deformation interface may redirect it
		uint32_t expectedMeshIdentityLo = 0;
		uint32_t expectedMeshIdentityHi = 0;
		uint32_t flags = 0;                 // CLodInstanceFlags
		uint32_t stableId = 0;              // the host's stable scene id, unchanged when a transform row is recycled
	};

	// The row CLod's shaders read for desc. Flags and the stable id live elsewhere on the GPU (object flags and the stable
	// id are on the transform row), so they are not part of it.
	inline CLodDrawRecord MakeCLodDrawRecord(const CLodInstanceDesc& desc) {
		CLodDrawRecord record{};
		record.meshTemplateIndex = desc.meshTemplateIndex;
		record.instanceTransformIndex = desc.transformIndex;
		record.clodOffsetIndex = desc.clodOffsetIndex;
		record.skinnedAssemblyPlacementIndex = desc.assemblyPlacementIndex;
		record.skinningTypeSlot = desc.skinSlot;
		record.expectedMeshIdentityLo = desc.expectedMeshIdentityLo;
		record.expectedMeshIdentityHi = desc.expectedMeshIdentityHi;
		return record;
	}

	// How a host that keeps no draw-record store of its own adds, changes and removes CLod instances. AddInstances writes
	// one handle per desc into outHandles (sized like descs). BasicRenderer does not use it: its ObjectManager is the
	// table's writer (see above).
	class ICLodInstanceSink {
	public:
		virtual ~ICLodInstanceSink() = default;
		virtual void AddInstances(std::span<const CLodInstanceDesc> descs, std::span<CLodInstanceHandle> outHandles) = 0;
		virtual void UpdateInstances(std::span<const CLodInstanceHandle> handles, std::span<const CLodInstanceDesc> descs) = 0;
		virtual void RemoveInstances(std::span<const CLodInstanceHandle> handles) = 0;
	};

	// The instances of one host object whose transform changed, with the flags they share.
	struct CLodInstanceChange {
		std::span<const CLodInstanceHandle> instances;
		uint32_t flags = 0;  // CLodInstanceFlags
	};

	// Per-frame instance changes CLod's caches react to (virtual shadow page invalidation).
	class ICLodInstanceChanges {
	public:
		virtual ~ICLodInstanceChanges() = default;
		// Calls visit once per host object whose transform changed this frame and that casts shadows, in the host's order.
		// Called on the thread the host syncs its scene on, after that sync and before the host clears its change marks.
		virtual void ForEachMovedShadowCaster(const std::function<void(const CLodInstanceChange&)>& visit) const = 0;
	};

} // namespace clod
