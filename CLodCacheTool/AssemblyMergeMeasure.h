#pragma once

#include <filesystem>

// Builds a cached assembly with a skeleton again as the import does, saves nothing, and compares every merged node with the items below it,
// in the bind pose and in poses of the skeleton. Items that a node holds exactly have no portal in the entry, so they are not in the
// comparison, and blended ones that the import kept open merge here. nodes: a CSV with a row for each node; empty: none.
// Returns the process's exit code.
int MeasureAssemblyMerge(const std::filesystem::path& assembly, const std::filesystem::path& nodes);
