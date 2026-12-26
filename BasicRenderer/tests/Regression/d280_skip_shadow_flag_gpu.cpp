// BasicRenderer's implementation of CLod's instance loader (ClodHostLoadInstanceTransform, clodHostScene.hlsli) hands on the flag of an
// object that is left out of the shadow maps: OBJECT_FLAG_SKIP_SHADOW_PASS (ShaderBuffers.h), read by CLod's object culling as
// CLOD_INSTANCE_FLAG_NO_SHADOW.
// Expected values: the object's bits 0 and 1, no others. Control: the winding bit arrives, and an object without flags has none.
// The two bits are written out below as ShaderBuffers.h has them. Covers the loader, not the CPU side that sets the bit or the culling that reads it.
// WARP with BR_GPU_TESTS_WARP=1. Returns 0 pass, 1 bug, 2 broken control or setup.
#include <cstdio>
#include <exception>

#include "limits_args_kernel.h"
#include "vsm6_shader_text.h"

namespace {

using namespace limits_test;

constexpr uint32_t kReverseWinding = 1u << 0;
constexpr uint32_t kSkipShadow = 1u << 1;

const char* const kKernel = R"(
[numthreads(1, 1, 1)]
void CSMain()
{
    RWStructuredBuffer<uint> results = ResourceDescriptorHeap[UintRootConstant0];
    [loop]
    for (uint flags = 0u; flags < 8u; ++flags)
    {
        results[flags] = ClodHostLoadInstanceTransform(flags).flags;
    }
}
)";

int Run() {
	const std::string types = ReadText(CLOD_SCENE_TYPES);
	std::string text;
	for (size_t at = types.find("static const uint CLOD_INSTANCE_FLAG_"); at != std::string::npos;
		at = types.find("static const uint CLOD_INSTANCE_FLAG_", at + 1)) {
		text += types.substr(at, types.find('\n', at) + 1 - at);
	}
	text += vsm_review::Block(types, "struct ClodInstanceTransform");
	text += vsm_review::Block(ReadText(BR_SHADER_STRUCTS), "struct PerObjectBuffer");
	// An object whose flags are its index.
	text += "PerObjectBuffer LoadInstanceTransform(uint index) { PerObjectBuffer object = (PerObjectBuffer)0; object.objectFlags = index; return object; }\n";
	text += vsm_review::Block(ReadText(CLOD_HOST_SCENE), "ClodInstanceTransform ClodHostLoadInstanceTransform(");
	text += kKernel;

	Gpu gpu;
	gpu.MakeWords(0, 8);
	const auto pipeline = gpu.Compile("skip_shadow_flag", "CSMain", text, {});
	std::array<uint32_t, kRootConstants> constants{};
	constants[0] = Gpu::Uav(0);
	gpu.Run(pipeline.Get(), constants, { 1, 1, 1 });
	const auto got = gpu.Read(0);

	if (got[0] != 0u || got[kReverseWinding] != kReverseWinding) {
		std::printf("CONTROL broken: flags 0 and 1 arrive as %u and %u\n", got[0], got[1]);
		return 2;
	}
	for (uint32_t flags = 0; flags < 8u; ++flags) {
		const uint32_t expected = flags & (kReverseWinding | kSkipShadow);
		if (got[flags] != expected) {
			std::printf("BUG: object flags %u: expected instance flags %u, got %u\n", flags, expected, got[flags]);
			return 1;
		}
	}
	std::printf("ok\n");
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
