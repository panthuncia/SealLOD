// The deferred pass's simple class shades its grid in two dispatches where the sun has a virtual shadow map (deferred.hlsl,
// DEFERRED_SUN_SHADOW 1 and 2). Together they must light each pixel with the occlusion the one dispatch (0) gives it, and write the
// same debug payload: with the lights on and off, with and without the ray traced sun mask, and in and out of a shadow map debug view.
// Compiles deferred.hlsl's own text around its sun shadow against stand-ins for the surface and the lookup, and checks that mistakes
// planted in it are found. WARP with BR_GPU_TESTS_WARP=1. Runs from the renderer's runtime directory (dxcompiler.dll). Returns 0
// pass, 1 bug, 2 broken control or setup.
#include <cstdio>
#include <exception>

#include "limits_args_kernel.h"

namespace {

using namespace limits_test;

constexpr uint32_t kWidth = 96, kHeight = 40, kPixels = kWidth * kHeight;
constexpr uint32_t kResult = 0, kDebug = 1, kSunShadow = 2, kRayTraced = 3; // buffers
constexpr uint32_t kResultWords = 4, kDebugWords = 2;

std::string Replaced(std::string text, const std::string& from, const std::string& to) {
	size_t found = 0;
	for (size_t at = 0; (at = text.find(from, at)) != std::string::npos; at += to.size(), ++found) text.replace(at, from.size(), to);
	Require(found != 0, "the shader has no \"" + from + "\"");
	return text;
}

// The harness has buffers only.
std::string AsBuffers(std::string text) {
	text = Replaced(text, "RWTexture2D<", "RWStructuredBuffer<");
	text = Replaced(text, " Texture2D<", " StructuredBuffer<");
	return Replaced(text, "[pixel]", "[pixel.y * 96u + pixel.x]");
}

// One dispatch of the pass: `split` is DEFERRED_SUN_SHADOW, `text` deferred.hlsl from the lighting options to the lighting.
std::string Shader(uint32_t split, const std::string& text) {
	const std::string uav = std::to_string(Gpu::Uav(kResult)) + "u", debug = std::to_string(Gpu::Uav(kDebug)) + "u",
					  rayTraced = std::to_string(Gpu::Srv(kRayTraced)) + "u";
	return "#define DEFERRED_SUN_SHADOW " + std::to_string(split) + "\n"
		"#define ResourceDescriptorIndex(x) x\n#define OptionalResourceDescriptorIndex(x) x\n"
		"namespace Builtin { static const uint DebugVisualization = " + debug + "; namespace RayTracing { static const uint SunShadow = " + rayTraced + "; } }\n"
		R"(
#define SHADOWING_MODE_VIRTUAL_SHADOW_MAPS 1u
#define DEBUG_SENTINEL 0xFFFFFFFFu
uint GetRootDeferredSunShadow() { return UintRootConstant23; }
bool GetRootEnablePunctualLights() { return UintRootConstant25 != 0u; }
bool GetRootEnableRayTracedSunShadow() { return UintRootConstant28 != 0u; }
uint GetRootScreenSpaceAOMode() { return 0u; }
uint DeferredShadowingMode() { return SHADOWING_MODE_VIRTUAL_SHADOW_MAPS; }
struct Camera { float unused; };
struct FragmentInfo { uint2 pixel; };
struct FormSurface { uint id; };
struct DirectLightingOptions
{
    bool punctualLights, virtualShadowMaps, sunShadowKnown;
    float sunOcclusion;
    uint2 sunShadowDebugPayload;
};
DirectLightingOptions MakeDirectLightingOptions(bool lights, uint mode)
{
    DirectLightingOptions options;
    options.punctualLights = lights;
    options.virtualShadowMaps = mode == SHADOWING_MODE_VIRTUAL_SHADOW_MAPS;
    options.sunShadowKnown = false;
    options.sunOcclusion = 0.0f;
    options.sunShadowDebugPayload = uint2(DEBUG_SENTINEL, DEBUG_SENTINEL);
    return options;
}
void GetFragmentInfoCanonicalSurface(uint2 pixel, float3 view, float3 positionVS, float3 positionWS, uint mode, out FragmentInfo fragment) { fragment.pixel = pixel; }
// Every eleventh pixel has no closure.
bool FormSurfaceLoad(FragmentInfo fragment, uint header, out FormSurface surface)
{
    surface.id = fragment.pixel.y * 96u + fragment.pixel.x;
    return surface.id % 11u != 0u;
}
// Every third surface turns away from the sun. The occlusion needs all of a float's bits.
void LightingSunShadowFirst(FragmentInfo fragment, FormSurface surface, Camera camera, inout DirectLightingOptions options)
{
    if (!options.punctualLights || !options.virtualShadowMaps || surface.id % 3u == 0u) return;
    options.sunOcclusion = max(options.sunOcclusion, frac(float(surface.id) * 0.7548776662f));
    if (UintRootConstant0 != 0u) options.sunShadowDebugPayload = uint2(surface.id, 7u);
}
void WriteDebugPixel(RWStructuredBuffer<uint2> target, uint2 pixel, uint2 payload) { target[pixel.y * 96u + pixel.x] = payload; }
[numthreads(8, 8, 1)] void CSMain(uint3 id : SV_DispatchThreadID)
{
    const uint2 pixel = id.xy;
    const uint header = 0u;
    const float3 viewDirWS = 0.0f, positionVS = 0.0f, positionWS = 0.0f;
    const Camera mainCamera = (Camera)0;
)" + AsBuffers(text) + R"(
    const bool lit = FormSurfaceLoad(fragmentInfo, header, surface);
    RWStructuredBuffer<uint4> result = ResourceDescriptorHeap[)" + uav + R"(];
    result[pixel.y * 96u + pixel.x] = uint4(asuint(lightingOptions.sunOcclusion), lightingOptions.sunShadowKnown ? 1u : 0u, surface.id, lit ? 1u : 0u);
    if (lit && lightingOptions.sunShadowDebugPayload.x != DEBUG_SENTINEL)
    {
        RWStructuredBuffer<uint2> debugView = ResourceDescriptorHeap[Builtin::DebugVisualization];
        WriteDebugPixel(debugView, pixel, lightingOptions.sunShadowDebugPayload);
    }
}
)";
}

class SunSplit {
public:
	SunSplit() {
		m_gpu.MakeWords(kResult, kPixels * kResultWords, kResultWords);
		m_gpu.MakeWords(kDebug, kPixels * kDebugWords, kDebugWords);
		m_gpu.MakeWords(kSunShadow, kPixels);
		m_gpu.MakeWords(kRayTraced, kPixels);
		std::vector<uint32_t> mask(kPixels);
		for (uint32_t i = 0; i < kPixels; ++i) {
			const float value = float(i % 5u) * 0.2f;
			std::memcpy(&mask[i], &value, 4u);
		}
		m_gpu.Write(kRayTraced, mask);
	}

	// How many words the two dispatches of `split` leave different from the one dispatch of `whole`, over all cases.
	uint32_t Differences(const std::string& whole, const std::string& split) {
		const auto one = Compile("SunWhole", 0u, whole), first = Compile("SunFirst", 1u, split), second = Compile("SunSecond", 2u, split);
		uint32_t wrong = 0;
		for (uint32_t choice = 0; choice < 8u; ++choice) {
			std::array<uint32_t, kRootConstants> constants{};
			constants[0] = choice & 1u; // a debug view of the shadow map
			constants[23] = Gpu::Uav(kSunShadow);
			constants[25] = (choice >> 1u) & 1u;
			constants[28] = (choice >> 2u) & 1u;
			const auto expected = Shade({ one.Get() }, constants);
			const auto got = Shade({ first.Get(), second.Get() }, constants);
			for (size_t i = 0; i < expected.size(); ++i) wrong += expected[i] != got[i] ? 1u : 0u;
		}
		return wrong;
	}

private:
	ComPtr<ID3D12PipelineState> Compile(const char* name, uint32_t split, const std::string& text) { return m_gpu.Compile(name, "CSMain", Shader(split, text), {}); }

	std::vector<uint32_t> Shade(const std::vector<ID3D12PipelineState*>& dispatches, const std::array<uint32_t, kRootConstants>& constants) {
		// What an earlier frame or another texture at the same place may have left.
		m_gpu.Write(kSunShadow, std::vector<uint32_t>(kPixels, 0x7F800000u));
		m_gpu.Write(kResult, std::vector<uint32_t>(kPixels * kResultWords, 0xCDCDCDCDu));
		m_gpu.Write(kDebug, std::vector<uint32_t>(kPixels * kDebugWords, 0xCDCDCDCDu));
		for (ID3D12PipelineState* dispatch : dispatches) m_gpu.Run(dispatch, constants, { kWidth / 8u, kHeight / 8u, 1u });
		auto words = m_gpu.Read(kResult);
		const auto debug = m_gpu.Read(kDebug);
		words.insert(words.end(), debug.begin(), debug.end());
		return words;
	}

	Gpu m_gpu;
};

int Run() {
	const std::string text = Between(ReadText(DEFERRED_SHADER), "    DirectLightingOptions lightingOptions = Make", "    LightingOutput lightingOutput = ");
	SunSplit split;
	struct Mistake {
		const char *name, *from, *to;
	};
	const Mistake mistakes[] = {
		{ "the shadow is not written", "sunShadow[pixel] = lightingOptions.sunOcclusion;", "sunShadow[pixel];" },
		{ "the shadow is read a pixel beside", "lightingOptions.sunOcclusion = sunShadow[pixel];", "lightingOptions.sunOcclusion = sunShadow[pixel ^ uint2(1u, 0u)];" },
		{ "the ray traced mask is left out", "lightingOptions.sunOcclusion = rayTracedSun[pixel];", "" },
		{ "the lookup is made again", "    lightingOptions.sunShadowKnown = true;\n#elif", "#elif" },
		{ "the debug view is not written", "WriteDebugPixel(sunDebug, pixel, lightingOptions.sunShadowDebugPayload);", "" },
		{ "the shadow loses precision", "sunShadow[pixel] = lightingOptions.sunOcclusion;", "sunShadow[pixel] = f16tof32(f32tof16(lightingOptions.sunOcclusion));" },
	};
	for (const Mistake& mistake : mistakes) {
		std::string wrong = Replaced(text, mistake.from, mistake.to);
		// AsBuffers knows only the plain index.
		if (wrong.find("[pixel ^ uint2(1u, 0u)]") != std::string::npos) wrong = Replaced(wrong, "[pixel ^ uint2(1u, 0u)]", "[pixel.y * 96u + (pixel.x ^ 1u)]");
		if (split.Differences(text, wrong) == 0u) {
			std::printf("CONTROL broken: not found: %s\n", mistake.name);
			return 2;
		}
	}
	std::puts("CONTROL ok");
	if (const uint32_t wrong = split.Differences(text, text)) {
		std::printf("BUG limits-3: expected two dispatches to leave what one does, got %u different words\n", wrong);
		return 1;
	}
	std::puts("PASS limits-3");
	return 0;
}

} // namespace

int main() {
	int result = 2;
	try {
		result = Run();
	} catch (const std::exception& e) {
		std::printf("setup threw: %s\n", e.what());
	}
	std::fflush(stdout);
	return result;
}
