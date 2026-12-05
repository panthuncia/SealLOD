#pragma once

// The shaders' copy of CLod's meshlet and page-tile sizes. The format is the CLod module's (CLod/clodPageFormat.h in
// Plugins/ClusterLOD/include, used by its generator, cache and page decoder); the runtime's shaders live here until they move
// to the module, and read this copy. Common/defines.h includes it. CLodPageFormatSync (ctest) fails if the two differ.

#define MS_MESHLET_SIZE 128
#define MS_MESHLET_MIN_SIZE 64

// Cluster LOD page-tile constants
#define CLOD_MAX_CLUSTERS_PER_GROUP 512
#define CLOD_PAGE_SIZE 256*1024
#define CLOD_PAGE_HEADER_SIZE 64        // 16 x uint32
#define CLOD_MESHLET_DESCRIPTOR_SIZE 48  // 12 x uint32 = 3 x Load4
