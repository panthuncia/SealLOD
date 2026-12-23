#pragma once
// The material program table's counts (docs/material/Materials_Program_Bins.md), for hosts and the demo's material.programs command.

#include <cstdint>

namespace br::diagnostics {

	struct MaterialProgramStats {
		uint32_t programs = 0;               // generated programs with a bin or waiting for one
		uint32_t retiredPrograms = 0;        // programs whose bin was released after they went unused
		uint32_t binsHeld = 0;               // registry slots held by programs
		uint32_t binEnd = 0;                 // one past the highest bin held; stays put when released bins are reused
		uint32_t liveRows = 0;               // material rows evaluated by a program
		uint32_t pendingRows = 0;            // rows waiting for their program to compile, or for its pipeline or bin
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
		uint32_t missingStreamPairs = 0;     // (material row, mesh) pairs reported for a geometry stream the mesh lacks (OP8.3)
	};

	// The stats as of the program table's last commit.
	MaterialProgramStats LastMaterialProgramStats();

} // namespace br::diagnostics
