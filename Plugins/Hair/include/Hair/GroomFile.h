#pragma once

#include "Hair/GroomBuilder.h"
#include "Hair/HairMath.h"

#include <cstdint>
#include <filesystem>
#include <string>

namespace br::hair {

// Bump with any change to GroomFileHeader, to the array list, or to a struct in HairGPUTypes.h.
// 2: the guides' sag-free rest state (GuideRest). 3: the rod solver's (GuideRodRest). 4: the guides' physical material
// in the header, and no GuideRest (the sagfree solver is gone). 5: the guides' own rest points and point counts (step S4f).
// 6: the rig (step S7): ties, guide constraints and bundles, and the strand record's tie parameter and bundle.
inline constexpr std::uint32_t kGroomSchemaVersion = 6u;
inline constexpr char kGroomFileMagic[8] = { 'B', 'R', 'G', 'R', 'O', 'O', 'M', '\0' };

// The arrays of a BuiltGroom, in file order.
enum class GroomFileArray : std::uint32_t {
    Clusters,
    Aggregates,
    Strands,
    RootBindings,
    GuideBindings,
    GuideStrandIndices,
    GuideLevelOffsets,
    Points,
    GuideRodRest,
    GuideRestPoints,  // step S4f: the guides' own rest points (Float3)
    GuidePointCounts, // and each guide's point count
    Ties,             // step S7: HairTie
    GuideConstraints, // HairGuideConstraint, by rank (empty without a rig)
    Bundles,          // HairBundle
    Count
};

struct GroomFileArrayDesc {
    std::uint64_t byteOffset; // from the start of the file
    std::uint32_t count;      // elements
    std::uint32_t stride;     // bytes per element; must equal the reader's struct size
};

// A .groom file is this header followed by the raw arrays (little-endian, no compression).
struct GroomFileHeader {
    char magic[8];
    std::uint32_t schemaVersion;
    std::uint32_t headerBytes;
    std::uint64_t fileBytes;
    Float3 boundsMin;
    Float3 boundsMax;
    GroomFileArrayDesc arrays[static_cast<std::uint32_t>(GroomFileArray::Count)];
    GroomPhysicalMaterial material; // BuiltGroom::material
};
static_assert(sizeof(GroomFileHeader) == 320u);

bool SaveGroomFile(const std::filesystem::path& path, const BuiltGroom& groom, std::string* error = nullptr);

// Checks the magic, schema version, sizes and every array's bounds, then runs ValidateBuiltGroom. Returns false and
// sets `error` (when given) on any failure; `groom` is left empty in that case.
bool LoadGroomFile(const std::filesystem::path& path, BuiltGroom& groom, std::string* error = nullptr);

} // namespace br::hair
