#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include <BasicRenderer/Assets/ClusterLODTypes.h>

namespace br::render {

// A skeleton of a template that the wind moves.
struct SkinnedAssemblySlot {
	std::uint32_t typeSlot = 0xFFFFFFFFu;      // the skinning row of the skeleton's type
	std::uint32_t transformIndex = 0xFFFFFFFFu; // SkinnedAssemblyPlacementGPU::slotTransformIndex
	org::clod::BoundingSphere bounds{};         // what the skeleton moves; radius 0: all of the template
};

// A template's skeletons in the order of their slots. Null: the wind moves none.
using SkinnedAssemblySlots = std::shared_ptr<const std::vector<SkinnedAssemblySlot>>;

[[nodiscard]] inline std::uint32_t FirstSkinnedTypeSlot(const SkinnedAssemblySlots& slots) {
	return slots && !slots->empty() ? slots->front().typeSlot : 0xFFFFFFFFu;
}

// Whether two templates are posed by the same skeletons, so that the parts of one object share its placement records.
[[nodiscard]] inline bool SameSkeletons(const SkinnedAssemblySlots& a, const SkinnedAssemblySlots& b) {
	if (a == b) return true;
	if (!a || !b || a->size() != b->size()) return false;
	for (std::size_t slot = 0; slot < a->size(); ++slot) {
		if ((*a)[slot].typeSlot != (*b)[slot].typeSlot || (*a)[slot].transformIndex != (*b)[slot].transformIndex) return false;
	}
	return true;
}

}
