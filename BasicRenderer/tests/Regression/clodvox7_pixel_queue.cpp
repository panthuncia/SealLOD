// Review 2026-12-26, round 7, area clodvox, F1: the voxel raster traces every pixel it queues (voxelSoftwareRaster.hlsl).
//
// The queue's functions and the loop of VoxelRasterRasterizeClusterQueued that fills and drains it are cut from the shader. Only the
// ray trace and the write are replaced: each queued pixel counts as a hit, and the write counts it. Expected: each pixel of each
// cube's rectangle once, since the loop's tasks cover them and nothing here rejects one.
// The production group is one wave of 32 lanes; here it is one wave of the device's smallest size, with the same proportions.
// WARP with BR_GPU_TESTS_WARP=1. Runs from the renderer's runtime directory (dxcompiler.dll). Returns 0 pass, 1 bug, 2 broken
// control or setup, 77 without wave operations.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <string>
#include <vector>

#include "Regression/limits_args_kernel.h"

namespace {

using namespace limits_test;

constexpr uint32_t kOutput = 0, kCubes = 1; // buffers
constexpr uint32_t kMaxCubes = 16; // CLOD_VOXEL_RASTER_CUBE_BATCH_SIZE
constexpr uint32_t kMaxWidth = 256; // pixels a cube can have here
constexpr uint32_t kLaneWord = kMaxCubes * kMaxWidth; // where the shader reports its lane count

std::string Struct(const std::string& source, const std::string& name) { return Between(source, "struct " + name, "};") + "};\n"; }

// Every "static const uint <prefix>..." line.
std::string Constants(const std::string& source, const std::string& prefix) {
	const std::string start = "static const uint " + prefix;
	std::string text;
	for (size_t at = source.find(start); at != std::string::npos; at = source.find(start, at + 1u)) {
		text += source.substr(at, source.find(';', at) + 1u - at) + "\n";
	}
	Require(!text.empty(), "the shader has no " + prefix);
	return text;
}

std::string Body(uint32_t lanes) {
	const std::string source = ReadText(VOXEL_RASTER_SHADER);
	std::string body =
		"#define PSO_SKINNED 0\n"
		"#define CLOD_SW_RASTER_OUTPUT_VIRTUAL_SHADOW 0\n"
		"#define CLOD_VOXEL_RASTER_ENABLE_DEPTH_PRETEST 0\n"
		"#define CLOD_VOXEL_RASTER_DEFER_TRACE_BASIS_ACTIVE 0\n"
		"#define CLOD_VOXEL_RASTER_DEBUG_VIS 0\n"
		"#define VOXEL_RASTER_DEPTH_PRETEST_VISIBILITY_PARAM\n"
		"#define VOXEL_RASTER_DEPTH_PRETEST_VISIBILITY_ARG\n"
		"#define VOXEL_RASTER_OUTPUT_TARGET_PARAMS , uint visibilityBuffer\n"
		"#define VOXEL_RASTER_OUTPUT_TARGET_ARGS , visibilityBuffer\n";
	body += "static const uint VOXEL_RASTER_THREADS_PER_GROUP = " + std::to_string(lanes) + "u;\n";
	body += "static const uint VOXEL_RASTER_WAVE_SIZE = " + std::to_string(lanes) + "u;\n";
	body += "static const uint VOXEL_RASTER_PIXEL_QUEUE_CAPACITY = " + std::to_string(4u * lanes) + "u;\n";
	body += "static const uint VOXEL_RASTER_WAVE_PIXEL_QUEUE_CAPACITY = " + std::to_string(4u * lanes) + "u;\n";
	body += Constants(source, "WG_COUNTER_VOXEL_RASTER_");
	body += Constants(source, "VOXEL_RASTER_TRACE_");
	body += Between(source, "struct VoxelRasterPreparedCube", "struct VoxelRasterObjectInputs");
	body += Struct(source, "VoxelRasterRigidSetup");
	body += "struct VoxelRasterRayProjectionSetup { uint unused; };\n"
			"groupshared uint gs_voxelRasterPixelQueue[" + std::to_string(4u * lanes) + "];\n"
			"groupshared VoxelRasterPreparedCube gs_voxelRasterPreparedCubes[" + std::to_string(kMaxCubes) + "];\n"
			"void VoxelRasterTelemetryAdd(uint counterIndex, uint value) {}\n"
			"float3 VoxelRasterRayOriginCubeFromCoord(uint cubeCoordPacked, float3 cameraOriginLocal, VoxelRasterVoxelSetup voxelSetup) { return 0.0f.xxx; }\n"
			"uint VoxelRasterTracePixel(uint2 pixel, float2 targetDimsInv, VoxelRasterRayProjectionSetup projectionSetup, float4 viewToLocalX,\n"
			"    float4 viewToLocalY, float4 viewToLocalZ, float3 rayOriginCube, float voxelWidth, uint2 occupancyMask, float rayOriginViewZ,\n"
			"    float3 localViewZ, out float linearDepth)\n"
			"{\n"
			"    linearDepth = 1.0f;\n"
			"    return VOXEL_RASTER_TRACE_HIT;\n"
			"}\n"
			"void VoxelRasterWriteHit(uint2 pixel, float linearDepth, uint visibleClusterIndex, uint cubeOffset, uint visibilityBuffer)\n"
			"{\n"
			"    RWStructuredBuffer<uint> output = ResourceDescriptorHeap[" + std::to_string(Gpu::Uav(kOutput)) + "u];\n"
			"    InterlockedAdd(output[cubeOffset * " + std::to_string(kMaxWidth) + "u + pixel.x], 1u);\n"
			"}\n";
	body += Between(source, "uint VoxelRasterPackQueuedPixelCoords(", "#endif") + "\n";
	std::string fill = Between(source, "uint2 VoxelRasterQueueLocalPixelFromLinear(", "void VoxelRasterBuildDeferredTraceBases(");
	fill.resize(fill.rfind("#if ")); // the condition around the function that ends the text
	body += fill + "\n";
	body += Between(source, "void VoxelRasterTraceQueuedPixels(", "void VoxelRasterFinishQueuedCubeBatch(");
	body += "[WaveSize(" + std::to_string(lanes) + ")]\n[numthreads(" + std::to_string(lanes) + ", 1, 1)]\n"
			"void CSMain(uint GI : SV_GroupIndex)\n"
			"{\n"
			"    StructuredBuffer<uint> cubes = ResourceDescriptorHeap[" + std::to_string(Gpu::Srv(kCubes)) + "u];\n"
			"    RWStructuredBuffer<uint> lanesOutput = ResourceDescriptorHeap[" + std::to_string(Gpu::Uav(kOutput)) + "u];\n"
			"    const uint batchQueuedCubeCount = UintRootConstant0;\n"
			"    const uint batchMaxPixelCount = UintRootConstant1;\n"
			"    if (GI == 0u)\n"
			"    {\n"
			"        lanesOutput[" + std::to_string(kLaneWord) + "u] = WaveGetLaneCount();\n"
			"        for (uint cube = 0u; cube < batchQueuedCubeCount; ++cube)\n"
			"        {\n"
			"            VoxelRasterPreparedCube prepared = (VoxelRasterPreparedCube)0;\n"
			"            prepared.packedPixelDims = VoxelRasterPackPixelDims(cubes[cube], 1u);\n"
			"            gs_voxelRasterPreparedCubes[cube] = prepared;\n"
			"        }\n"
			"    }\n"
			"    GroupMemoryBarrierWithGroupSync();\n"
			"    const uint waveLane = WaveGetLaneIndex();\n"
			"    const uint waveQueueBase = 0u;\n"
			"    const uint batchCubeCount = batchQueuedCubeCount;\n"
			"    const uint batchFirstCubeOffset = 0u;\n"
			"    const uint visibleClusterIndex = 0u;\n"
			"    const uint visibilityBuffer = 0u;\n"
			"    const float2 targetDimsInv = 1.0f.xx;\n"
			"    const float voxelWidth = 1.0f;\n"
			"    const VoxelRasterRayProjectionSetup projectionSetup = (VoxelRasterRayProjectionSetup)0;\n"
			"    const VoxelRasterVoxelSetup voxelSetup = (VoxelRasterVoxelSetup)0;\n"
			"    const VoxelRasterRigidSetup rigidSetup = (VoxelRasterRigidSetup)0;\n    ";
	body += Between(source, "const uint batchTaskCount = batchQueuedCubeCount * batchMaxPixelCount;", "VoxelRasterFinishQueuedCubeBatch();");
	body += "\n}\n";
	return body;
}

class QueueKernel {
public:
	explicit QueueKernel(uint32_t lanes) : m_lanes(lanes) {
		m_pipeline = m_gpu.Compile("clodvox7_pixel_queue", "CSMain", Body(lanes), {});
		m_gpu.MakeWords(kCubes, kMaxCubes);
		m_gpu.MakeWords(kOutput, kLaneWord + 1u);
	}

	// How many pixels of the cubes' rectangles, `widths` pixels by one, are not traced exactly once.
	uint32_t Wrong(const std::vector<uint32_t>& widths) {
		m_gpu.Write(kCubes, widths);
		m_gpu.Write(kOutput, std::vector<uint32_t>(kLaneWord + 1u, 0u));
		std::array<uint32_t, kRootConstants> constants{};
		constants[0] = static_cast<uint32_t>(widths.size());
		constants[1] = *std::max_element(widths.begin(), widths.end());
		m_gpu.Run(m_pipeline.Get(), constants, { 1u, 1u, 1u });
		const std::vector<uint32_t> words = m_gpu.Read(kOutput);
		Require(words[kLaneWord] == m_lanes, "the group is not one wave of the size asked for");
		uint32_t wrong = 0;
		for (uint32_t cube = 0; cube < kMaxCubes; ++cube) {
			const uint32_t width = cube < widths.size() ? widths[cube] : 0u;
			for (uint32_t x = 0; x < kMaxWidth; ++x) wrong += words[cube * kMaxWidth + x] != (x < width ? 1u : 0u) ? 1u : 0u;
		}
		return wrong;
	}

private:
	Gpu m_gpu;
	uint32_t m_lanes;
	ComPtr<ID3D12PipelineState> m_pipeline;
};

int Run() {
	bool isWarp = false;
	D3D12_FEATURE_DATA_D3D12_OPTIONS1 options{};
	Check(slab_gpu_test::TestDevice(isWarp)->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS1, &options, sizeof(options)), "OPTIONS1");
	const uint32_t lanes = options.WaveLaneCountMin;
	if (!options.WaveOps || lanes < 4u || lanes > 128u) {
		std::printf("SKIP: waves of 4 to 128 lanes are needed, the device has %u\n", lanes);
		return 77;
	}
	QueueKernel kernel(lanes);
	// Cubes of one size: every push of the loop but the last fills the wave.
	const uint32_t equal = kernel.Wrong(std::vector<uint32_t>(8u, lanes + 1u));
	const uint32_t single = kernel.Wrong({ lanes + 3u });
	if (equal != 0u || single != 0u) {
		std::printf("CONTROL FAILED: the pixels of equal cubes are each traced once (%u and %u are not)\n", equal, single);
		return 2;
	}
	std::puts("CONTROL ok");
	// One cube a little larger than the others, so that some tasks have no pixel.
	uint32_t batches = 0, wrong = 0;
	std::string first;
	for (uint32_t count = 2u; count <= kMaxCubes; ++count) {
		std::vector<uint32_t> widths{ lanes + 1u };
		while (widths.size() < count) widths.push_back(1u + (static_cast<uint32_t>(widths.size()) * 7u) % lanes);
		const uint32_t lost = kernel.Wrong(widths);
		if (lost == 0u) continue;
		if (first.empty()) {
			for (const uint32_t width : widths) first += " " + std::to_string(width);
		}
		++batches;
		wrong += lost;
	}
	if (wrong != 0u) {
		std::printf("BUG clodvox-F1: expected every queued pixel to be traced once, got %u that are not, in %u of 15 batches (%u lanes; first with cubes of%s pixels)\n", wrong,
			batches, lanes, first.c_str());
		return 1;
	}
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
