// Review round 8, finding shadows-3: a "Directional VSM Texel Density" bias below 0 (the slider goes to -4, "-1 doubles" the density)
// shrinks every sun clip (once it outweighs the automatic bias, which is 2 at the default page count), but not the distance up to which receivers choose it. They then look outside their clip, where no page is
// marked, and are lit.
//
// The bias goes through the VSM's settings and resolution config, the clips are the renderer's (setupDirectionalClipmaps, scaled by 2^bias
// as LightManager.cpp does), and the clip a receiver looks in is VsmSelectClipmapIndex of the production vsmClipmap.hlsli.
// Expected value: page marking requests the selected clip only (VsmMarkBlocksCSMain), so a receiver has to lie inside it: its distance
// across the light is at most the clip's half extent.
// Controls: that holds at a bias of 0 and at the default one.
// WARP with BR_GPU_TESTS_WARP=1. Returns 0 pass, 1 bug, 2 broken control or setup.
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <vector>

#include <ORGModuleServices/Modules/DefaultModuleHost.h>
#include <ORGVirtualShadowMaps/VsmLayout.h>
#include <ORGVirtualShadowMaps/VsmServices.h>
#include <ORGVirtualShadowMaps/VsmSettingNames.h>
#include <ORGVirtualShadowMaps/VsmSettings.h>

#include "Utilities/Utilities.h"

#include "limits_args_kernel.h"

namespace {

using namespace limits_test;

constexpr uint32_t kClips = 22;           // VsmDefaultClipmapCount
constexpr float kSceneExtent = 237000.0f; // a terrain of 41 by 41 cells of 4096 units
constexpr std::array<float, 6> kDistances = { 30.0f, 100.0f, 450.0f, 1700.0f, 6000.0f, 40000.0f };

const char* const kKernel = R"(
#include "VsmShaders/vsmClipmap.hlsli"
[numthreads(1, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    StructuredBuffer<uint> distances = ResourceDescriptorHeap[UintRootConstant0];
    RWStructuredBuffer<uint> results = ResourceDescriptorHeap[UintRootConstant1];
    results[id.x] = VsmSelectClipmapIndex(float3(asfloat(distances[id.x]), 0.0f, 0.0f), 0.0f.xxx, asfloat(UintRootConstant2),
        asfloat(UintRootConstant3), UintRootConstant4);
}
)";

// How many of the receivers lie outside the clip they look in, with the setting at `setting` and the automatic bias on or off.
uint32_t Outside(Gpu& gpu, ID3D12PipelineState* pipeline, float setting, bool automatic) {
	org::modules::DefaultSettingsService settings;
	org::vsm::Services services;
	services.settings = &settings;
	org::vsm::RegisterSettings(services);
	Require(settings.SetSetting(org::vsm::VsmDirectionalAutoLodBiasSettingName, org::modules::SettingValue{ automatic }), "the automatic bias was refused");
	settings.SetSetting(org::vsm::VsmDirectionalLodBiasSettingName, org::modules::SettingValue{ double{ setting } }); // a fix may refuse it
	const float bias = org::vsm::ReadResolutionConfig(services).directionalLodBias;

	// The sun at the zenith, so distances along x are across the light.
	const auto clips = setupDirectionalClipmaps(static_cast<int>(kClips), DirectX::XMVectorSet(0.0f, -1.0f, 0.0f, 0.0f), DirectX::XMVectorZero(),
		DirectX::XMVectorSet(0.0f, 0.0f, 1.0f, 0.0f), DirectX::XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f), 0.1f, DirectX::XMConvertToRadians(70.0f),
		16.0f / 9.0f, std::vector<float>(kClips, 50000.0f), 100.0f, kSceneExtent, std::exp2(bias));
	Require(clips.size() == kClips, "the clip count is wrong");

	std::array<uint32_t, kRootConstants> constants{};
	constants[0] = Gpu::Srv(0);
	constants[1] = Gpu::Uav(1);
	constants[2] = std::bit_cast<uint32_t>(clips.front().size / static_cast<float>(org::vsm::VsmFixedVirtualResolution));
	constants[3] = std::bit_cast<uint32_t>(bias);
	constants[4] = kClips;
	gpu.Run(pipeline, constants, { static_cast<uint32_t>(kDistances.size()), 1, 1 });
	const auto selected = gpu.Read(1);

	uint32_t outside = 0;
	std::printf("setting %g, automatic bias %s, bias %g\n", setting, automatic ? "on" : "off", bias);
	for (size_t i = 0; i < kDistances.size(); ++i) {
		Require(selected[i] < kClips, "the selected clip is out of range");
		const float halfExtent = 0.5f * clips[selected[i]].size;
		const bool inside = kDistances[i] <= halfExtent;
		std::printf("  %g units: clip %u, half extent %g%s\n", kDistances[i], selected[i], halfExtent, inside ? "" : ", outside");
		outside += inside ? 0u : 1u;
	}
	return outside;
}

int Run() {
	Gpu gpu;
	gpu.MakeWords(0, static_cast<uint32_t>(kDistances.size()));
	gpu.MakeWords(1, static_cast<uint32_t>(kDistances.size()));
	std::vector<uint32_t> words;
	for (const float distance : kDistances) words.push_back(std::bit_cast<uint32_t>(distance));
	gpu.Write(0, words);
	const auto pipeline = gpu.Compile("shadows_negative_bias", "CSMain", kKernel, { STAGED_SHADERS_DIR });

	if (Outside(gpu, pipeline.Get(), 0.0f, false) != 0u || Outside(gpu, pipeline.Get(), org::vsm::VsmDefaultDirectionalLodBias, true) != 0u) {
		std::puts("CONTROL broken: a receiver is outside its clip at a bias of 0 or the default settings");
		return 2;
	}
	std::puts("CONTROL ok: every receiver is inside its clip at a bias of 0 and the default settings");
	// Without the automatic bias, and at the slider's end with it.
	const uint32_t manual = Outside(gpu, pipeline.Get(), -1.0f, false), automatic = Outside(gpu, pipeline.Get(), -4.0f, true);
	if (manual != 0u || automatic != 0u) {
		std::printf("BUG shadows-3: expected 0 receivers outside the clip they look in, got %u of %zu at -1 without the automatic bias and %u at -4 with it\n",
			manual, kDistances.size(), automatic);
		return 1;
	}
	std::puts("PASS shadows-3");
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
