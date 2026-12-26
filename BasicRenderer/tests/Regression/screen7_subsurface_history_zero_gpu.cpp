// GPU (WARP with BR_GPU_TESTS_WARP=1). The ray traced subsurface pass's accumulation on a surface that was unlit for a few frames and is
// then lit. The accumulation is a mean over at most 64 frames, so under a constant estimate of 1 it must reach 1 whatever it held before.
//
// The kernel is the accumulation block of RtSubsurfaceResolveCS, cut from rayTracedSubsurfaceResolve.hlsl at run time with its two limits:
// one thread per case and frames in a loop, with the held history the block's own result of the frame before. aroundLight, the light of
// the pixels around, is the block's input: that of the estimate where the light reaches them too, 0 for a pixel with no neighbours of its
// surface. A single outlier among lit neighbours must still be clamped, to 4 times what they have.
// Runs from the renderer's runtime directory (dxcompiler.dll). Returns 0 pass, 1 bug, 2 broken control or setup.
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <string>
#include <vector>

#include "limits_args_kernel.h" // tests/Regression

namespace {

using namespace limits_test;

constexpr uint32_t kOutput = 0, kCases = 5, kWords = 3;
constexpr uint32_t kDarkFrames = 8, kLitFrames = 600;

std::string Kernel(const std::string& shader) {
	const std::string limits = Between(shader, "#define RT_SUBSURFACE_HISTORY_MAX", "\n") + "\n" + Between(shader, "#define RT_SUBSURFACE_FIREFLY", "\n") + "\n";
	const std::string block = Between(shader, "    if (heldWeight > 0.05f) {", "    history[id.xy] =");
	return limits +
		"float4 Accumulate(float4 held, float heldWeight, float3 estimate, float aroundLight)\n{\n"
		"    const float3 luminance = float3(0.2126f, 0.7152f, 0.0722f);\n"
		"    const bool sampled = true;\n"
		"    float count = 1.0f;\n" + block +
		"    return float4(estimate, count);\n}\n"
		"[numthreads(1, 1, 1)] void CSMain(uint3 id : SV_DispatchThreadID)\n{\n"
		"    RWStructuredBuffer<uint> output = ResourceDescriptorHeap[" + std::to_string(Gpu::Uav(kOutput)) + "u];\n"
		"    float4 history = 0.0f.xxxx;\n"
		"    float weight = 0.0f;\n" // the first frame has no history
		"    const float before = id.x == 0u ? 0.5f : (id.x == 1u || id.x == 4u) ? 1.0f : 0.0f;\n"
		"    float peak = 0.0f;\n"
		"    [loop] for (uint frame = 0u; frame < UintRootConstant0 + UintRootConstant1; ++frame) {\n"
		"        const float light = frame < UintRootConstant0 ? before : 1.0f;\n"
		"        const bool firefly = id.x == 4u && frame == UintRootConstant0;\n"
		"        history = Accumulate(history, weight, (firefly ? 100.0f : light).xxx, id.x == 3u ? 0.0f : light);\n"
		"        peak = max(peak, history.g);\n"
		"        weight = 1.0f;\n"
		"    }\n"
		"    output[id.x * 3u] = asuint(history.g);\n"
		"    output[id.x * 3u + 1u] = asuint(history.a);\n"
		"    output[id.x * 3u + 2u] = asuint(peak);\n"
		"}\n";
}

int Run() {
	Gpu gpu;
	const auto pipeline = gpu.Compile("SubsurfaceAccumulation", "CSMain", Kernel(ReadText(RT_SUBSURFACE_RESOLVE_SHADER)), {});
	gpu.MakeWords(kOutput, kCases * kWords);
	std::array<uint32_t, kRootConstants> constants{};
	constants[0] = kDarkFrames;
	constants[1] = kLitFrames;
	gpu.Run(pipeline.Get(), constants, { kCases, 1u, 1u });
	const auto words = gpu.Read(kOutput);
	const auto light = [&](uint32_t test) { return std::bit_cast<float>(words[test * kWords]); };
	const auto frames = [&](uint32_t test) { return std::bit_cast<float>(words[test * kWords + 1u]); };
	const float peak = std::bit_cast<float>(words[4u * kWords + 2u]);

	const auto lit = [&](uint32_t test) { return std::abs(light(test) - 1.0f) < 0.05f; };
	if (!lit(0u) || !lit(1u) || frames(0u) < 8.0f) {
		std::printf("CONTROL broken: from 0.5 the history reached %g, from 1 %g, after %g frames; expected 1\n", light(0u), light(1u), frames(0u));
		return 2;
	}
	std::printf("CONTROL ok: a history of 0.5 and one of 1 both reach the estimate of 1\n");
	int result = 0;
	if (!(light(2u) > 0.5f)) {
		std::printf("BUG screen-2: expected a history of 0 to reach the estimate of 1 in %u frames, got %g\n", kLitFrames, light(2u));
		result = 1;
	}
	if (!(light(3u) > 0.5f)) {
		std::printf("BUG screen-2: expected a history of 0 without neighbours to reach the estimate of 1 in %u frames, got %g\n", kLitFrames, light(3u));
		result = 1;
	}
	// 1 + (4 - 1) / 9 after a mean of 8 frames; 12 unclamped.
	if (!(peak < 1.5f)) {
		std::printf("BUG screen-2: expected a sample of 100 over a history of 1 to be clamped to 4 (mean 1.33), got a mean of %g\n", peak);
		result = 1;
	}
	if (result != 0) return result;
	std::printf("PASS\n");
	return 0;
}

} // namespace

int main() {
	int result = 2;
	try {
		result = Run();
	} catch (const std::exception& e) {
		std::printf("CONTROL broken: setup threw: %s\n", e.what());
	}
	std::fflush(stdout);
	return result;
}
