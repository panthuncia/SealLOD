#pragma once

#include "Hair/GroomSource.h"

#include <filesystem>
#include <string>

namespace br::hair {

// Step S7: a groom's rig (ties, pins, bundles: GroomSource) read from JSON, the sidecar next to a groom file or hair.load's
// `rig`. Positions and lengths are in the groom's space as the builder gets it (after a file's unit scale, axis turn and
// offset). docs/hair.md, "Ties, bundles and braids (S7)", has the format. Membership is resolved against the source's
// strands: a tie's `strands: "through"` takes every strand that crosses the ring's plane within its radius (at its first
// such crossing), a list of strand indices takes those at their crossing (or nearest approach); a bundle's members are a
// list of strand indices, each joining the rod at its point nearest the rod's root. Returns false with `error` on a
// malformed rig or one that leaves the source inconsistent (ValidateGroomSource); the source's rig is replaced.
bool ReadGroomRig(const std::string& json, GroomSource& source, std::string* error = nullptr);
bool LoadGroomRigFile(const std::filesystem::path& path, GroomSource& source, std::string* error = nullptr);

// Where a groom file's sidecar is: "<file>.rig.json" (wStraight.hair -> wStraight.hair.rig.json).
inline std::filesystem::path GroomRigSidecarPath(const std::filesystem::path& groomPath)
{
    std::filesystem::path sidecar = groomPath;
    sidecar += ".rig.json";
    return sidecar;
}

} // namespace br::hair
