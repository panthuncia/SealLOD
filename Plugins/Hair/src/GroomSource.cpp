#include "Hair/GroomSource.h"

namespace br::hair {

std::string ValidateGroomSource(const GroomSource& groom)
{
    const std::size_t strandCount = groom.StrandCount();
    const std::size_t pointCount = groom.positions.size();
    if (strandCount == 0u) {
        return pointCount == 0u && groom.widths.empty() ? std::string{} : "groom has points but no strands";
    }
    if (groom.strandPointOffsets.front() != 0u || groom.strandPointOffsets.back() != pointCount) {
        return "strand point offsets do not span the point array";
    }
    for (std::size_t strand = 0; strand < strandCount; ++strand) {
        const std::uint32_t begin = groom.strandPointOffsets[strand];
        const std::uint32_t end = groom.strandPointOffsets[strand + 1u];
        if (end < begin || end - begin < 2u) {
            return "strand " + std::to_string(strand) + " has fewer than two points";
        }
    }
    if (groom.widths.size() != pointCount) {
        return "width count does not match point count";
    }
    if (!groom.colors.empty() && groom.colors.size() != pointCount) {
        return "colour count does not match point count";
    }
    const auto perStrandOk = [strandCount](std::size_t size) { return size == 0u || size == strandCount; };
    if (!perStrandOk(groom.guideFlags.size())) return "guide flag count does not match strand count";
    if (!perStrandOk(groom.groupIds.size())) return "group id count does not match strand count";
    if (!perStrandOk(groom.rootUVs.size())) return "root UV count does not match strand count";
    if (!perStrandOk(groom.closestGuides.size())) return "closest guide count does not match strand count";
    if (!perStrandOk(groom.closestGuideWeights.size())) return "closest guide weight count does not match strand count";
    if (groom.closestGuides.size() != groom.closestGuideWeights.size()) {
        return "closest guides and their weights must be supplied together";
    }
    for (const auto& guides : groom.closestGuides) {
        for (const std::int32_t guide : guides) {
            if (guide < -1 || guide >= static_cast<std::int64_t>(strandCount)) {
                return "closest guide index is out of range";
            }
        }
    }
    // Step S7: the rig.
    if (!perStrandOk(groom.strandTies.size()) || groom.strandTieArcLengths.size() != groom.strandTies.size()) return "strand tie arrays do not match the strand count";
    if (!perStrandOk(groom.strandBundles.size()) || groom.strandBundleArcLengths.size() != groom.strandBundles.size() ||
        (!groom.strandBundleOffsets.empty() && groom.strandBundleOffsets.size() != groom.strandBundles.size())) {
        return "strand bundle arrays do not match the strand count";
    }
    if (groom.ties.size() > 32u) return "more than 32 ties"; // HAIR_MAX_TIES
    for (const GroomTie& tie : groom.ties) {
        if (!(tie.radius > 0.0f) || !(Length(tie.axis) > 0.0f)) return "a tie needs a positive radius and an axis";
        if (!(tie.staticFriction >= 0.0f) || !(tie.kineticFriction >= 0.0f) || !(tie.grip >= 0.0f)) return "a tie's friction and grip must not be negative";
        for (const GroomTie::BundleMember& member : tie.bundles) {
            if (member.bundle >= groom.bundles.size()) return "a tie names a bundle that does not exist";
        }
    }
    for (const GroomPin& pin : groom.pins) {
        if (pin.tie >= static_cast<std::int32_t>(groom.ties.size()) || pin.tie < -1) return "a pin names a tie that does not exist";
        if (pin.from < 0.0f || (pin.to >= 0.0f && pin.to < pin.from)) return "a pin's range is empty or negative";
    }
    for (const GroomBundle& bundle : groom.bundles) {
        if (bundle.rod.size() < 3u || !(bundle.radius > 0.0f) || !(bundle.fibreCount >= 1.0f)) return "a bundle needs a rod of three points, a radius and fibres";
        if (bundle.guideStrand >= static_cast<std::int32_t>(strandCount)) return "a bundle's guide strand is out of range";
    }
    for (std::size_t strand = 0; strand < groom.strandTies.size(); ++strand) {
        if (groom.strandTies[strand] < -1 || groom.strandTies[strand] >= static_cast<std::int32_t>(groom.ties.size())) return "a strand names a tie that does not exist";
        if (groom.strandTies[strand] >= 0 && !(groom.strandTieArcLengths[strand] > 0.0f)) return "a tied strand needs a positive tie arc length";
    }
    for (std::size_t strand = 0; strand < groom.strandBundles.size(); ++strand) {
        if (groom.strandBundles[strand] < -1 || groom.strandBundles[strand] >= static_cast<std::int32_t>(groom.bundles.size())) return "a strand names a bundle that does not exist";
    }
    return {};
}

} // namespace br::hair
