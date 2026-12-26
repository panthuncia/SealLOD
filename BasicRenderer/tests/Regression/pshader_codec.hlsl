// Review 2026-12-26, round 4 (pshader): the shader block encoders, for pshader_codec.cpp. t0 holds 16 texels a block, RGBA in byte units;
// PSHADER_CODEC picks the encoder.
#include "slab_gpu_test_count.hlsli"

#if PSHADER_CODEC == 0
#include "include/bc7Mode6.hlsli"
#elif PSHADER_CODEC == 1
#include "TerrainShaders/include/terrainBc7Mode6.hlsli"
#else
#include "TerrainShaders/include/terrainBc5Encode.hlsli"
#endif

StructuredBuffer<float4> g_texels : register(t0);
RWStructuredBuffer<uint4> g_blocks : register(u0);

[numthreads(16, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
	if (id.x >= SLAB_GPU_TEST_CASE_COUNT(float4) / 16u)
	{
		return;
	}
#if PSHADER_CODEC <= 1
	float4 samples[16];
	for (uint i = 0u; i < 16u; ++i)
	{
		samples[i] = g_texels[id.x * 16u + i];
	}
	g_blocks[id.x] = EncodeMode6Samples(samples).words;
#else
	float red[16];
	float green[16];
	for (uint i = 0u; i < 16u; ++i)
	{
		const float4 texel = g_texels[id.x * 16u + i];
		red[i] = texel.x;
		green[i] = texel.y;
	}
	g_blocks[id.x] = Bc5EncodeBlock(red, green);
#endif
}
