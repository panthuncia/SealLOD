#pragma once

// CLod's meshlet and page-tile sizes, shared by its C++ (generator, cache, page decoder) and its shaders. Part of the cache
// format: CLodCache::ComputeBuildConfigHash covers MS_MESHLET_SIZE, and the page layout depends on the rest. Plain macros, so
// C++ and HLSL read the same text. BasicRenderer's Common/defines.h includes this file.

#define MS_MESHLET_SIZE 128
#define MS_MESHLET_MIN_SIZE 64

// Cluster LOD page-tile constants
#define CLOD_MAX_CLUSTERS_PER_GROUP 512
#define CLOD_PAGE_SIZE 256*1024
#define CLOD_PAGE_HEADER_SIZE 64        // 16 x uint32
#define CLOD_MESHLET_DESCRIPTOR_SIZE 48  // 12 x uint32 = 3 x Load4
