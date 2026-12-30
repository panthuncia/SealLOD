#pragma once

#include <unordered_set>

#include <BasicRenderer/Pipeline/DrawWorkload.h>
#include "BasicRenderer/Pipeline/RasterBucketFlags.h"

struct TechniqueDescriptor {
	std::unordered_set<RenderPhase> passes; // Which render passes (those that do per-object work) this technique participates in.
	bool alphaBlend = false; // Blended (OIT): draws in the transparent phases.
	bool alphaTest = false;  // Masked: alpha-tested in every raster.
	MaterialRasterFlags rasterFlags = MaterialRasterFlagsNone; // Any difference here requires a separate raster PSO.
	// CLod draws it in the transparent phase instead of the opaque one. A mesh is in the phases of one material, so a palette holds only one kind.
	bool DrawsBlended() const noexcept { return alphaBlend && !alphaTest; }
	// alphaBlend and alphaTest packed (DrawWorkloadKey::BlendBits), for logs.
	uint32_t BlendBits() const noexcept { return (alphaBlend ? 1u : 0u) | (alphaTest ? 2u : 0u); }
	struct Hasher {
		size_t operator()(TechniqueDescriptor const& td) const noexcept {
			return std::hash<uint64_t>()((uint64_t{ td.rasterFlags } << 2) | (td.alphaBlend ? 1u : 0u) | (td.alphaTest ? 2u : 0u));
		}
	};
	bool operator==(TechniqueDescriptor const& o) const noexcept {
		return alphaBlend == o.alphaBlend && alphaTest == o.alphaTest && rasterFlags == o.rasterFlags;
	}
};
