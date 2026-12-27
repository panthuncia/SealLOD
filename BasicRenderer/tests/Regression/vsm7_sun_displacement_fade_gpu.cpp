// Review round 7, finding vsm-2: the Reyes shadow raster fades displacement by the distance to the sun clip's own eye, which stands
// five clip extents behind the clip. The surface a receiver sees displaced then casts its undisplaced shape.
//
// The clips are the renderer's (setupDirectionalClipmaps); the clip a receiver looks in and the fade run as HLSL cut from the
// production shaders (VsmSelectClipmapIndex, CLodReyesDisplacementFade), called with the camera of the view (its eye, its
// projection's x scale, orthographic or not) as
// ReyesPatchVirtualShadowRasterCS and ReyesPatchRasterCS do through ClodHostDisplacePatchTriangle.
// Expected value: the fade is by "distance from the camera" (shaders/host/clod/clod_material_displacement.hlsli), so a surface within
// the start distance is fully displaced, in its shadow as on screen. A distance of a tenth of the start leaves room for a fix that
// fades by clip. A surface past the end distance is not displaced on screen, so its shadow must not be either.
// The bias is the one the default settings give, and the clips' view distance is what CLod's frame constants carry for it.
// Controls: the main view's fade is 1 there and 0 beyond the end distance; the point is inside the clip the receiver looks in.
// WARP with BR_GPU_TESTS_WARP=1. Returns 0 pass, 1 bug, 2 broken control or setup.
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <string>
#include <vector>

#include <ORGVirtualShadowMaps/VsmLayout.h>

#include "Utilities/Utilities.h"

#include "limits_args_kernel.h"
#include "vsm6_shader_text.h"

namespace {

using namespace limits_test;

constexpr uint32_t kClips = 22;            // VsmDefaultClipmapCount
// The default settings (VsmSettings.cpp): 4096 pages and the automatic bias on top of the manual one.
const float kLodBias = org::vsm::ResolveResolutionConfig({ .maxPhysicalPages = 4096u, .autoLodBias = true }).directionalLodBias;
constexpr float kFadeStart = 2000.0f;      // terrainParallaxFadeStartDistance, RendererSettings.cpp
constexpr float kFadeEnd = 3000.0f;        // terrainParallaxFadeEndDistance
constexpr float kSceneExtent = 237000.0f;  // a terrain of 41 by 41 cells of 4096 units (TerrainManager's hypot)

const char* const kKernel = R"(
[numthreads(1, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    StructuredBuffer<float4> eyes = ResourceDescriptorHeap[UintRootConstant0];
    StructuredBuffer<float4> points = ResourceDescriptorHeap[UintRootConstant1];
    RWStructuredBuffer<uint4> results = ResourceDescriptorHeap[UintRootConstant2];
    const float clip0Texel = asfloat(UintRootConstant3);
    const float fadeStart = asfloat(UintRootConstant5);
    const float fadeEnd = asfloat(UintRootConstant6);

    const float3 position = points[id.x].xyz;
    const uint clip = VsmSelectClipmapIndex(position, 0.0f.xxx, clip0Texel, asfloat(UintRootConstant4), UintRootConstant7);
    ClodCullingCamera mainCamera = (ClodCullingCamera)0; // at the origin
    mainCamera.projX = 1.0f;
    ClodCullingCamera shadowCamera = (ClodCullingCamera)0;
    shadowCamera.positionWorldSpace = float4(eyes[clip].xyz, 1.0f);
    shadowCamera.projX = eyes[clip].w;
    shadowCamera.isOrtho = 1u;
    shadowCamera.sunClipViewDistance = asfloat(UintRootConstant8);
    results[id.x] = uint4(clip, asuint(CLodReyesDisplacementFade(fadeStart, fadeEnd, mainCamera, position)),
        asuint(CLodReyesDisplacementFade(fadeStart, fadeEnd, shadowCamera, position)), 0u);
}
)";

int Run() {
	const auto clips = setupDirectionalClipmaps(static_cast<int>(kClips),
		DirectX::XMVector3Normalize(DirectX::XMVectorSet(-0.1f, -0.9f, -0.5f, 0.0f)), DirectX::XMVectorZero(),
		DirectX::XMVectorSet(0.0f, 0.0f, 1.0f, 0.0f), DirectX::XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f), 0.1f, DirectX::XMConvertToRadians(70.0f),
		16.0f / 9.0f, std::vector<float>(kClips, 50000.0f), 100.0f, kSceneExtent, std::exp2(kLodBias));
	Require(clips.size() == kClips, "the clip count is wrong");

	const std::array<DirectX::XMFLOAT4, 4> points = { DirectX::XMFLOAT4{ 200.0f, 0.0f, 0.0f, 1.0f }, DirectX::XMFLOAT4{ 0.0f, 0.0f, 120.0f, 1.0f },
		DirectX::XMFLOAT4{ 1200.0f, 0.0f, 0.0f, 1.0f }, DirectX::XMFLOAT4{ 5000.0f, 0.0f, 0.0f, 1.0f } };
	constexpr size_t kFar = 3; // the point past the end distance; the others are within the start distance
	std::vector<uint32_t> eyeWords, pointWords;
	const auto append = [](std::vector<uint32_t>& words, const DirectX::XMFLOAT4& v) {
		for (const float f : { v.x, v.y, v.z, v.w }) words.push_back(std::bit_cast<uint32_t>(f));
	};
	for (const auto& clip : clips) {
		DirectX::XMFLOAT4X4 projection;
		DirectX::XMStoreFloat4x4(&projection, clip.orthoMatrix);
		// The view's positionWorldSpace (LightManager.cpp), and its projX (ClodBuildCullingCamera) in w.
		append(eyeWords, { clip.worldCenter.x, clip.worldCenter.y, clip.worldCenter.z, projection._11 });
	}
	for (const auto& point : points) append(pointWords, point);

	const std::string transition = ReadText(CLOD_REYES_TRANSITION);
	std::string text = "#include \"VsmShaders/vsmClipmap.hlsli\"\n";
	text += vsm_review::Block(ReadText(CLOD_SCENE_TYPES), "struct ClodCullingCamera");
	text += vsm_review::Block(transition, "float CLodReyesFadeStartDistance(");
	text += vsm_review::Block(transition, "float CLodReyesFadeEndDistance(");
	text += vsm_review::Block(transition, "float CLodReyesFadeDistance(");
	text += vsm_review::Block(transition, "float CLodReyesDisplacementFade(");
	text += kKernel;

	Gpu gpu;
	gpu.MakeWords(0, static_cast<uint32_t>(eyeWords.size()), 4);
	gpu.MakeWords(1, static_cast<uint32_t>(pointWords.size()), 4);
	gpu.MakeWords(2, static_cast<uint32_t>(points.size()) * 4u, 4);
	gpu.Write(0, eyeWords);
	gpu.Write(1, pointWords);
	std::array<uint32_t, kRootConstants> constants{};
	constants[0] = Gpu::Srv(0);
	constants[1] = Gpu::Srv(1);
	constants[2] = Gpu::Uav(2);
	constants[3] = std::bit_cast<uint32_t>(clips.front().size / 16384.0f); // VsmFixedVirtualResolution texels
	constants[4] = std::bit_cast<uint32_t>(kLodBias);
	constants[5] = std::bit_cast<uint32_t>(kFadeStart);
	constants[6] = std::bit_cast<uint32_t>(kFadeEnd);
	constants[7] = kClips;
	// As CLodStreamingBeginFramePass.cpp fills CLodFrameConstants::sunClipViewDistance.
	constants[8] = std::bit_cast<uint32_t>(org::vsm::VsmClipReadReach(kLodBias) * std::exp2(-0.5f));
	const auto pipeline = gpu.Compile("vsm_sun_displacement_fade", "CSMain", text, { STAGED_SHADERS_DIR });
	gpu.Run(pipeline.Get(), constants, { static_cast<uint32_t>(points.size()), 1, 1 });
	const auto results = gpu.Read(2);

	const auto clip = [&](size_t i) { return results[4 * i]; };
	const auto mainFade = [&](size_t i) { return std::bit_cast<float>(results[4 * i + 1]); };
	const auto shadowFade = [&](size_t i) { return std::bit_cast<float>(results[4 * i + 2]); };
	const auto distance = [&](size_t i) { return std::max({ std::abs(points[i].x), std::abs(points[i].y), std::abs(points[i].z) }); };
	bool controls = mainFade(0) == 1.0f && mainFade(1) == 1.0f && mainFade(2) == 1.0f && mainFade(kFar) == 0.0f;
	for (size_t i = 0; i < points.size(); ++i) controls = controls && clip(i) < kClips && 0.5f * clips[clip(i)].size > distance(i);
	if (!controls) {
		std::printf("CONTROL broken: main view fades %g %g %g %g (expected 1 1 1 0), clips %u %u %u %u\n", mainFade(0), mainFade(1), mainFade(2),
			mainFade(kFar), clip(0), clip(1), clip(2), clip(kFar));
		return 2;
	}
	std::puts("CONTROL ok: the main view displaces the near points fully and the far one not at all");
	bool bug = false;
	for (size_t i = 0; i < kFar; ++i) {
		std::printf("  %g units from the camera: clip %u, half extent %g\n", distance(i), clip(i), 0.5f * clips[clip(i)].size);
		if (shadowFade(i) > 0.99f) continue;
		std::printf("BUG vsm-2: expected displacement 1 in the sun's shadow of a surface %g units from the camera (fade starts at %g), got %g\n",
			distance(i), kFadeStart, shadowFade(i));
		bug = true;
	}
	if (shadowFade(kFar) != 0.0f) {
		std::printf("BUG vsm-2: expected displacement 0 in the sun's shadow of a surface %g units from the camera (faded out at %g), got %g\n",
			distance(kFar), kFadeEnd, shadowFade(kFar));
		bug = true;
	}
	if (bug) return 1;
	std::puts("PASS vsm-2");
	return 0;
}

} // namespace

int main() {
	try {
		return Run();
	} catch (const std::exception& e) {
		std::printf("CONTROL broken: %s\n", e.what());
		return 2;
	}
}
