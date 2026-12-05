#include <BasicRenderer/Pipeline/CLodRasterBucketTraits.h>

#include <BasicRenderer/Pipeline/RasterBucketFlags.h>

// BasicRenderer's raster buckets are keyed by MaterialRasterFlags. Its forward-shading bits (UV set count, vertex colour, the
// OpenPBR lobes) only choose defines for AVBOIT shading, so they have no trait.
uint32_t CLodHostRasterBucketTraits(uint32_t hostRasterFlags)
{
	uint32_t traits = CLodRasterBucketTraitNone;
	if ((hostRasterFlags & MaterialRasterFlagsAlphaTest) != 0u) {
		traits |= CLodRasterBucketTraitAlphaTest;
	}
	if ((hostRasterFlags & MaterialRasterFlagsDoubleSided) != 0u) {
		traits |= CLodRasterBucketTraitDoubleSided;
	}
	if ((hostRasterFlags & MaterialRasterFlagsGeometricDisplacement) != 0u) {
		traits |= CLodRasterBucketTraitDisplaced;
	}
	if ((hostRasterFlags & MaterialRasterFlagsSkinned) != 0u) {
		traits |= CLodRasterBucketTraitSkinned;
	}
	return traits;
}
