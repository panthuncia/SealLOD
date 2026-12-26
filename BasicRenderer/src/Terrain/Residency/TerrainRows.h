#pragma once

#include <ORGTerrainRVT/TerrainGpuTypes.h>

// The terrain module's material rows (Plugins/Terrain), published under org::terrain::res names.
using TerrainLayerGPU = org::terrain::gpu::TerrainLayerInfo;
using TerrainStochasticLayerGPU = org::terrain::gpu::TerrainStochasticLayerInfo;
using TerrainLayerRefGPU = org::terrain::gpu::TerrainLayerRefInfo;
using TerrainRegionGPU = org::terrain::gpu::TerrainRegionInfo;
using TerrainSetGPU = org::terrain::gpu::TerrainSetInfo;

// TerrainLayerGPU::normalChannels of a bound normal map: z is always rebuilt from x and y (channel 4), as a map can be compressed
// to two channels after it is bound, and its z then reads -1. Whatever binds a layer's normal map sets it.
inline constexpr org::terrain::gpu::uint3 kTerrainLayerNormalChannels{ 0u, 1u, 4u };
