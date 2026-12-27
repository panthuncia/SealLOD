#pragma once

#include <memory>
#include <optional>
#include <span>
#include <string>

#include "BasicRenderer/Scene/Animation/SkeletonArtifact.h"

class Animation;
class Skeleton;
struct ClusterLODAssemblySkeletonData;

namespace SkeletonArtifactCache {

std::optional<SkeletonArtifactReference> Save(const ClusterLODAssemblySkeletonData& source, std::string* error = nullptr);
std::shared_ptr<const SkeletonArtifactData> Load(const SkeletonArtifactReference& reference, std::string* error = nullptr);
std::shared_ptr<Skeleton> ResolveSkeleton(const SkeletonArtifactReference& reference, std::string* error = nullptr);

// The runtime animation of a skeleton with these joints.
std::shared_ptr<Animation> BuildAnimation(const SkeletonAnimationData& data, std::span<const std::string> jointNames);

}
