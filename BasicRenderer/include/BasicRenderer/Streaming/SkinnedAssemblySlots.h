#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include <BasicRenderer/Assets/ClusterLODTypes.h>

class Skeleton;

namespace br::render {

// A skeleton of a template or of a mesh instance.
struct SkinnedAssemblySlot {
	std::uint32_t typeSlot = 0xFFFFFFFFu;      // its skinning row: of the skeleton's type for a template, else the instance's own
	std::uint32_t transformIndex = 0xFFFFFFFFu; // SkinnedAssemblyPlacementGPU::slotTransformIndex
	org::clod::BoundingSphere bounds{};         // what the skeleton moves; radius 0: all of the template
	const Skeleton* windSkeleton = nullptr;     // its base when the wind moves it: the rows of one base then stand for each other
};

// The skeletons in the order of their slots. A template's is null when the wind does not move them all.
using SkinnedAssemblySlots = std::shared_ptr<const std::vector<SkinnedAssemblySlot>>;

[[nodiscard]] inline std::uint32_t FirstSkinnedTypeSlot(const SkinnedAssemblySlots& slots) {
	return slots && !slots->empty() ? slots->front().typeSlot : 0xFFFFFFFFu;
}

// Whether two templates are posed by the same skeletons, so that the parts of one object share its placement records.
[[nodiscard]] inline bool SameSkeletons(const SkinnedAssemblySlots& a, const SkinnedAssemblySlots& b) {
	if (a == b) return true;
	if (!a || !b || a->size() != b->size()) return false;
	for (std::size_t slot = 0; slot < a->size(); ++slot) {
		const SkinnedAssemblySlot& left = (*a)[slot];
		const SkinnedAssemblySlot& right = (*b)[slot];
		const bool sameWind = left.windSkeleton != nullptr && left.windSkeleton == right.windSkeleton;
		if ((left.typeSlot != right.typeSlot && !sameWind) || left.transformIndex != right.transformIndex) return false;
	}
	return true;
}

}
