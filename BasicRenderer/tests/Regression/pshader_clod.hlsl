// Review 2026-12-26, round 4 (pshader): CLod's and the virtual shadow maps' packing, barycentrics, SGGX sampler, assembly inverse and
// sphere occlusion test, for pshader_clod.cpp.
#define ResourceDescriptorIndex(name) 0u
#define OptionalResourceDescriptorIndex(name) 0u
#include "include/cbuffers.hlsli"
#include "CLodShaders/include/clodSceneTypes.hlsli"
#include "CLodShaders/include/clodStructs.hlsli"

// The host's scene interface, which clodAssemblyTransforms.hlsli calls and this test does not.
ClodInstanceTransform ClodHostLoadInstanceTransform(uint index)
{
	return (ClodInstanceTransform)0;
}
ClodDrawRecord ClodHostLoadDrawRecord(uint index)
{
	return (ClodDrawRecord)0;
}
ClodInstanceTransform ClodLoadInstanceTransform(ClodDrawRecord record)
{
	return (ClodInstanceTransform)0;
}

#include "CLodShaders/include/clodAssemblyTransforms.hlsli"
#include "CLodShaders/include/visibilityPacking.hlsli"
#include "CLodShaders/include/clodBarycentrics.hlsli"
#include "CLodShaders/include/sggxCommon.hlsli"
#include "CLodShaders/include/visibleClusterPacking.hlsli"
#include "CLodShaders/include/clodOcclusionCulling.hlsli"
#include "VsmShaders/vsmDepth.hlsli"
#include "pshader_case.hlsli"

[numthreads(64, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
	if (id.x >= SLAB_GPU_TEST_CASE_COUNT(PshaderCase))
	{
		return;
	}
	const PshaderCase k = g_pshaderCases[id.x];
	PshaderResult r = (PshaderResult)0;
#ifdef PSHADER_OCCLUSION
	// The sphere at a.xyz (view space, looking down -z) of radius a.w against the depth pyramid at heap index op.y, 90 degrees square.
	if (k.op.x == 0u)
	{
		r = PshaderEcho(k);
	}
	else
	{
		row_major float4x4 projection = (float4x4)0;
		projection[0][0] = 1.0f;
		projection[1][1] = 1.0f;
		ClodCamera camera = (ClodCamera)0;
		camera.projection = projection;
		camera.depthBufferArrayIndex = -1;
		camera.depthResX = PSHADER_HZB_SIZE;
		camera.depthResY = PSHADER_HZB_SIZE;
		camera.numDepthMips = PSHADER_HZB_MIPS;
		camera.UVScaleToNextPowerOf2 = float2(1.0f, 1.0f);
		// The four forms of the test, and the extents they share.
		bool culled;
		OcclusionCullingPerspectiveTexture2D(culled, uint2(PSHADER_HZB_SIZE, PSHADER_HZB_SIZE), PSHADER_HZB_MIPS, float2(1.0f, 1.0f), projection, k.a.xyz,
			-k.a.z, k.a.w, k.op.y);
		r.a.x = culled ? 1u : 0u;
		OcclusionCullingPerspectiveTexture2D(culled, camera, k.a.xyz, -k.a.z, k.a.w, k.op.y);
		r.a.y = culled ? 1u : 0u;
		OcclusionCullingPerspectiveTexture2D(culled, camera, k.a.xyz, -k.a.z, k.a.w, k.op.y, projection);
		r.a.z = culled ? 1u : 0u;
		OcclusionCulling(culled, camera, k.a.xyz, -k.a.z, k.a.w, projection, k.op.y);
		r.a.w = culled ? 1u : 0u;
		r.b = asuint(sphere_screen_extents(k.a.xyz, k.a.w, projection));
	}
#else
	switch (k.op.x)
	{
	case 0u:
		r = PshaderEcho(k);
		break;
	case 1u:
	{
		const uint64_t key = PackVisKey(k.a.x, k.op.y, k.op.z);
		float depth;
		uint cluster, tri;
		UnpackVisKey(key, depth, cluster, tri);
		r.a = uint4(asuint(depth), cluster, tri, asuint(UnpackVisKeyDepth(key)));
		r.b.xy = uint2(uint(key & (uint64_t)0xFFFFFFFFu), uint(key >> 32u));
		break;
	}
	case 2u:
	{
		const BarycentricDeriv bary = CalcFullBary(k.a, k.b, k.c, k.d.xy, k.d.zw);
		r.a.xyz = asuint(bary.m_lambda);
		r.a.w = ClodBarycentricDerivativesAreBackFacing(bary) ? 1u : 0u;
		r.b = asuint(float4(bary.m_ddx.xy, bary.m_ddy.xy));
		break;
	}
	case 3u:
		r.a.xyz = asuint(SGGXSampleVNDF(k.a, k.b.xyz, k.c.x, k.c.y));
		break;
	case 4u:
	{
		ClusterLODAssemblyTransform transform;
		transform.row0 = k.a;
		transform.row1 = k.b;
		transform.row2 = k.c;
		const ClusterLODAssemblyTransform inverse = CLodInvertAssemblyTransform(transform);
		// The inverse applied to d's image under the transform.
		const float4 p = float4(dot(k.a, float4(k.d.xyz, 1.0f)), dot(k.b, float4(k.d.xyz, 1.0f)), dot(k.c, float4(k.d.xyz, 1.0f)), 1.0f);
		r.a.xyz = asuint(float3(dot(inverse.row0, p), dot(inverse.row1, p), dot(inverse.row2, p)));
		r.b.xyz = asuint(float3(inverse.row0.x, inverse.row1.y, inverse.row2.z));
		break;
	}
	case 5u:
	{
		const uint4 cluster = CLodPackVisibleCluster(uint(k.a.x), uint(k.a.y), uint(k.a.z), uint(k.a.w), uint(k.b.x), uint(k.b.y) << 12u, uint(k.b.z));
		r.a = uint4(CLodVisibleClusterViewID(cluster), CLodVisibleClusterInstanceID(cluster), CLodVisibleClusterLocalMeshletIndex(cluster),
			CLodVisibleClusterGroupID(cluster));
		r.b = uint4(CLodVisibleClusterPageSlabDescriptorIndex(cluster), CLodVisibleClusterPageSlabByteOffset(cluster) >> 12u,
			CLodVisibleClusterShadowClipmapIndex(cluster), CLodVisibleClusterIsVoxel(cluster) ? 1u : 0u);
		break;
	}
	case 6u:
	{
		VsmClipmapInfo info = (VsmClipmapInfo)0;
		info.depthNear = k.a.y;
		info.depthRange = k.a.z;
		const uint encoded = VsmEncodeDepth(k.a.x, info);
		r.a.x = encoded;
		r.a.y = asuint(VsmDecodeDepth(encoded, info));
		r.a.z = VsmRebaseCachedDepthToCurrentPageSpace(encoded, info, k.a.w, 0.0f);
		r.a.w = asuint(VsmDecodeDepth(r.a.z, info));
		r.b.x = VsmRebaseCachedDepthToCurrentPageSpace(kVsmClearedDepth, info, k.a.w, 0.0f);
		r.b.y = VsmRebaseCachedDepthToCurrentPageSpace(kVsmMissingDepth, info, k.a.w, 0.0f);
		break;
	}
	case 7u:
	{
		const uint mip = k.op.y;
		const float2 canvas = VsmLocalMipCanvasUv(k.a.xy, mip);
		const uint2 page = VsmVirtualPageCoordsFromUv(canvas, kVsmMaxPageTableResolution);
		r.a.xy = page;
		r.a.z = VsmLocalMipForSlicePage(VsmLocalMipSliceOffset(mip), page);
		r.a.w = VsmLocalMipPagesPerAxis(mip);
		r.b.xy = VsmLocalMipPageOrigin(mip);
		r.b.z = VsmLocalMipSliceOffset(mip);
		const uint packed = VsmPackCandidateSlice(k.op.z, mip);
		r.b.w = VsmCandidateSlice(packed) | (VsmCandidateCoarsestMip(packed) << 24u);
		break;
	}
	case 8u:
	{
		uint2 block;
		uint clipmap;
		VsmUnpackBlockLinearIndex(VsmBlockLinearIndex(k.op.yz, k.op.w), block, clipmap);
		r.a.xyz = uint3(block, clipmap);
		r.b.xy = VsmPhysicalAtlasPixel(k.op.y, k.op.zw, kVsmMaxPhysicalAtlasPagesWide);
		r.b.z = kVsmPhysicalPageSize;
		r.b.w = kVsmMaxPhysicalAtlasPagesWide;
		break;
	}
	case 9u:
	{
		const uint2 lo = uint2(k.op.y & 3u, (k.op.y >> 2u) & 3u);
		const uint2 hi = uint2((k.op.y >> 4u) & 3u, (k.op.y >> 6u) & 3u);
		const uint rect = VsmPackBlockActiveRect(lo, hi, k.op.z != 0u);
		r.a = uint4(VsmUnpackBlockActiveRectMin(rect), VsmUnpackBlockActiveRectMax(rect));
		r.b.x = VsmBlockActiveRectOverflowed(rect) ? 1u : 0u;
		r.b.y = VsmBlockPageRectMask(lo, hi);
		uint2 boundsLo, boundsHi;
		VsmBlockPageMaskBounds(r.b.y, boundsLo, boundsHi);
		r.b.z = boundsLo.x | (boundsLo.y << 2u) | (boundsHi.x << 4u) | (boundsHi.y << 6u);
		r.b.w = VsmBlockMaskForPageRect(lo + 20u, hi + 20u, uint2(20u, 20u));
		break;
	}
	case 10u:
		r.a.x = VsmWrapPageCoord(k.op.y, k.op.z, k.op.w);
		r.a.zw = VsmReceiverMaskForPageRect(uint2(k.a.xy), uint2(k.a.zw), uint2(k.b.xy), uint(k.b.z));
		break;
	case 11u:
		r.a.x = asuint(VsmContinuousClipmapLevel(k.a.xyz, k.b.xyz, k.a.w, k.b.w, k.op.y));
		r.a.y = VsmSelectClipmapIndex(k.a.xyz, k.b.xyz, k.a.w, k.b.w, k.op.y);
		r.a.z = asuint(VsmContinuousTexelWorldSize(k.a.xyz, k.b.xyz, k.a.w, k.b.w, k.op.y));
		r.a.w = kVsmFixedVirtualResolution;
		break;
	default:
		break;
	}
#endif
	g_pshaderResults[id.x] = r;
}
