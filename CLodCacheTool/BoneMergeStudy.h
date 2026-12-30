#pragma once

#include <filesystem>

// A study, not part of any import: builds a cached assembly again with its skinned placements merged (ClusterLODMergeSettings::joints), saves it
// beside the original as another entry, and compares every merged node with the items below it, in the bind pose and in poses within the
// joints' bounds.
struct BoneMergeStudyOptions
{
	float jointErrorShare = 0.0f; // ClusterLODMergeSettings
	float unboundedAngle = 0.0f; // radians for the joints of a skeleton without wind; 0: they have no bound
	unsigned nodeBoneLimit = 16;
	float entryErrorRadiusFraction = 0.3f; // ClusterLODMergeSettings
	std::filesystem::path nodes; // a CSV with a row for each node; empty: none
};

// The process's exit code.
int RunBoneMergeStudy(const std::filesystem::path& assembly, const BoneMergeStudyOptions& options);
