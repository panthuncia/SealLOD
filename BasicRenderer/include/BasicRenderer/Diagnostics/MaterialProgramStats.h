#pragma once
// The material program table's counts (docs/material/Materials_Program_Bins.md), for hosts and the demo's material.programs command.

#include <cstdint>

namespace br::diagnostics {

	// Work that still reaches the fixed material path, per consumer (Materials_Cutover.md stage 14a). Goes with the fixed path.
	// Bin pixels are one frame's (the classification's per-bin counts); fragments and hits add up over a readback window
	// (`frames` frames).
	struct MaterialOldPathCounts {
		uint32_t mainPixels = 0;      // visibility-buffer pixels in fixed variant bins (not voxel, Reyes or terrain)
		uint32_t voxelPixels = 0;     // in fixed voxel bins
		uint32_t reyesPixels = 0;     // in fixed Reyes patch bins
		uint32_t terrainPixels = 0;   // always 0 since OP7.2: terrain is a program, with no bins of its own
		uint32_t forward = 0;         // AVBOIT fragments shaded by the fixed forward branch
		uint32_t deepVisibility = 0;  // deep visibility samples shaded by the fixed branch
		uint32_t rayHits = 0;         // reflection hits shaded by the fixed hit shade
		uint32_t rayHitsTerrain = 0;  // its terrain variant
		uint32_t pathHits = 0;        // path tracer hits on the general closest hit
		uint32_t pathHitsTerrain = 0; // on the terrain closest hit
		uint32_t frames = 0;          // commits the fragment and hit counts cover
		bool operator==(const MaterialOldPathCounts&) const = default;
	};

	struct MaterialProgramStats {
		uint32_t programs = 0;               // generated programs with a bin or waiting for one
		uint32_t retiredPrograms = 0;        // programs whose bin was released after they went unused
		uint32_t binsHeld = 0;               // registry slots held by programs
		uint32_t binEnd = 0;                 // one past the highest bin held; stays put when released bins are reused
		uint32_t liveRows = 0;               // material rows evaluated by a program
		uint32_t pendingRows = 0;            // rows waiting for their program's pipeline or bin
		uint32_t proxyRows = 0;              // rows rendering through the proxy program (stage 5c)
		uint32_t coalescedPrograms = 0;      // programs whose rows run on a family parent (stage 5d)
		uint32_t coalescedRows = 0;          // material rows live on a parent program's instance (coalesced or waiting)
		uint32_t instanceRows = 0;           // instance rows in the pool, in use or free
		uint32_t freeInstanceRows = 0;       // instance rows freed and not taken again
		uint32_t geometryVariantBins = 0;    // Reyes and voxel variant bins held (stage 3f)
		uint32_t displacementLiveRows = 0;   // material rows whose Reyes patches displace through their program (stage 4c2)
		uint64_t displacementDispatch = 0;   // the displacement dispatch the displacing passes ran at the last commit
		uint32_t forwardPrograms = 0;        // blended programs with a live forward bucket (stage 6)
		uint32_t forwardBuckets = 0;         // their live forward buckets, one per geometry key (stage 6c)
		uint32_t forwardLiveRows = 0;        // material rows whose clusters draw in their program's forward bucket
		uint32_t rayHitPrograms = 0;         // programs whose ray hit variant is built (stage 7)
		uint32_t rayHitLiveRows = 0;         // material rows whose reflection hits evaluate through their program
		uint32_t coverageLiveRows = 0;       // material rows whose coverage tests run their program (class 3, OP6.3b)
		uint32_t keyLiveRows = 0;            // material rows drawing in their program's raster key's bucket (OP6.5)
		MaterialOldPathCounts oldPath;       // the last readback's fixed-path work (stage 14a)
		MaterialOldPathCounts oldPathPeak;   // each count's largest value since launch (frames: the largest window; stage 14b)
	};

	// The stats as of the program table's last commit.
	MaterialProgramStats LastMaterialProgramStats();

} // namespace br::diagnostics
