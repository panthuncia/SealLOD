// Review 2026-12-26, round 6, area clodvox: the pixel rectangle the voxel raster traces for a cube (voxelSoftwareRaster.hlsl).
//
//   clodvox6_voxel_raster_bounds <F2|F3>
//
// F2: the rectangle holds the cube's projection, also away from the view axis. The reference is the cube's eight corners, projected
//     here in double precision.
// F3: the pixel count stored with a prepared cube is the rectangle's.
// The functions' own text is cut from the shader, as in tests/Regression/limits_voxel_raster_args_gpu_test.cpp. WARP with
// BR_GPU_TESTS_WARP=1. Runs from the renderer's runtime directory (dxcompiler.dll). Returns 0 pass, 1 bug, 2 broken control or setup.
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <string>
#include <vector>

#include "Regression/limits_args_kernel.h"

namespace {

using namespace limits_test;

constexpr uint32_t kOutput = 0; // buffer
constexpr uint32_t kSize = 4096; // the view's width and height in pixels

// "struct <name>" to the "};" that ends it.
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

struct Rect {
	uint32_t result = 0;
	int32_t minX = 0, minY = 0, maxX = 0, maxY = 0;
};

// A cube of half width kHalf in front of a camera at the origin that looks along z, x to the right and y up, with a 90 degree view.
constexpr float kHalf = 0.1f;
constexpr float kDepth = 10.0f;

class BoundsKernel {
public:
	BoundsKernel() {
		const std::string source = ReadText(VOXEL_RASTER_SHADER);
		std::string body = "#define CLOD_VOXEL_RASTER_FAST_SPHERE_PROJECT 1\n#define CLOD_VOXEL_RASTER_FACTORED_SKIN_TRANSFORMS 0\n#define PSO_SKINNED 0\n";
		body += Struct(ReadText(CLOD_SCENE_TYPES), "ClodCullingCamera");
		body += Struct(ReadText(CLOD_RASTER_TYPES), "ClodViewRasterInfo");
		body += Struct(source, "VoxelRasterProjectedCube");
		body += Constants(source, "VOXEL_RASTER_PROJECT_");
		body += Between(source, "uint VoxelRasterClampProjectedPixels(", "float4 VoxelRasterViewToLocalX(");
		body += "[numthreads(1, 1, 1)] void CSMain()\n"
				"{\n"
				"    RWStructuredBuffer<uint> output = ResourceDescriptorHeap[" + std::to_string(Gpu::Uav(kOutput)) + "u];\n"
				"    const float size = float(UintRootConstant0);\n"
				"    const float halfWidth = asfloat(UintRootConstant1);\n"
				"    const float cosYaw = asfloat(UintRootConstant2);\n"
				"    const float sinYaw = asfloat(UintRootConstant3);\n"
				"    const float3 cubeCenter = asfloat(uint3(UintRootConstant4, UintRootConstant5, UintRootConstant6));\n"
				"    ClodCullingCamera camera = (ClodCullingCamera)0;\n"
				"    camera.projX = 1.0f;\n"
				"    camera.projY = 1.0f;\n"
				"    camera.zNear = 0.1f;\n"
				"    camera.viewportWidth = size;\n"
				"    camera.viewportHeight = size;\n"
				"    camera.viewRightWorld = float4(1.0f, 0.0f, 0.0f, 0.0f);\n"
				"    camera.viewUpWorld = float4(0.0f, 1.0f, 0.0f, 0.0f);\n"
				"    camera.viewForwardWorld = float4(0.0f, 0.0f, 1.0f, 0.0f);\n"
				"    ClodViewRasterInfo rasterInfo = (ClodViewRasterInfo)0;\n"
				"    rasterInfo.scissorMaxX = UintRootConstant0;\n"
				"    rasterInfo.scissorMaxY = UintRootConstant0;\n"
				"    rasterInfo.viewportScaleX = 1.0f;\n"
				"    rasterInfo.viewportScaleY = 1.0f;\n"
				// Row vectors: the local x axis is the first row.
				"    const row_major float4x4 localToWorld = float4x4(\n"
				"        float4(cosYaw, 0.0f, sinYaw, 0.0f), float4(0.0f, 1.0f, 0.0f, 0.0f), float4(-sinYaw, 0.0f, cosYaw, 0.0f), float4(cubeCenter, 1.0f));\n"
				"    VoxelRasterProjectedCube projected = (VoxelRasterProjectedCube)0;\n"
				"    output[0] = VoxelRasterProjectCubeToPixels(float3(0.0f, 0.0f, 0.0f), localToWorld,\n"
				"        VoxelRasterComputeCubeSphereRadius(halfWidth, localToWorld), camera, rasterInfo, UintRootConstant0.xx, projected);\n"
				"    output[1] = asuint(projected.minPx.x);\n"
				"    output[2] = asuint(projected.minPx.y);\n"
				"    output[3] = asuint(projected.maxPx.x);\n"
				"    output[4] = asuint(projected.maxPx.y);\n"
				"}\n";
		m_pipeline = m_gpu.Compile("clodvox_bounds", "CSMain", body, {});
		m_gpu.MakeWords(kOutput, 5u);
	}

	Rect Project(double x, double y, double yaw) {
		std::array<uint32_t, kRootConstants> constants{};
		constants[0] = kSize;
		const float values[] = { kHalf, static_cast<float>(std::cos(yaw)), static_cast<float>(std::sin(yaw)), static_cast<float>(x), static_cast<float>(y), kDepth };
		for (size_t i = 0; i < std::size(values); ++i) constants[1u + i] = std::bit_cast<uint32_t>(values[i]);
		m_gpu.Run(m_pipeline.Get(), constants, { 1u, 1u, 1u });
		const std::vector<uint32_t> words = m_gpu.Read(kOutput);
		return { words[0], std::bit_cast<int32_t>(words[1]), std::bit_cast<int32_t>(words[2]), std::bit_cast<int32_t>(words[3]), std::bit_cast<int32_t>(words[4]) };
	}

private:
	Gpu m_gpu;
	ComPtr<ID3D12PipelineState> m_pipeline;
};

// How many pixels the cube's projection reaches past the rectangle, on its worst side.
double Missing(const Rect& rect, double x, double y, double yaw) {
	double lowX = 1e30, lowY = 1e30, highX = -1e30, highY = -1e30;
	for (int corner = 0; corner < 8; ++corner) {
		const double lx = (corner & 1) != 0 ? kHalf : -kHalf, ly = (corner & 2) != 0 ? kHalf : -kHalf, lz = (corner & 4) != 0 ? kHalf : -kHalf;
		const double wx = x + lx * std::cos(yaw) - lz * std::sin(yaw), wy = y + ly, wz = kDepth + lx * std::sin(yaw) + lz * std::cos(yaw);
		const double px = (wx / wz + 1.0) * 0.5 * kSize, py = (1.0 - wy / wz) * 0.5 * kSize;
		lowX = std::min(lowX, px), highX = std::max(highX, px);
		lowY = std::min(lowY, py), highY = std::max(highY, py);
	}
	return std::max({ rect.minX - lowX, highX - (rect.maxX + 1.0), rect.minY - lowY, highY - (rect.maxY + 1.0) });
}

int SphereBounds() {
	BoundsKernel kernel;
	const double quarter = 0.7853981633974483;
	const Rect middle = kernel.Project(0.0, 0.0, quarter);
	if (middle.result != 0u || Missing(middle, 0.0, 0.0, quarter) > 0.0) {
		std::printf("CONTROL FAILED: the rectangle of a cube on the view axis holds it (result %u, pixels %d..%d)\n", middle.result, middle.minX, middle.maxX);
		return 2;
	}
	std::puts("CONTROL ok");
	// Near the right edge of the view, a face diagonal turned the way the projection moves fastest: along (1, -x / z).
	const double tangent = 0.95, x = tangent * kDepth;
	const double yaw = std::atan2(-tangent, 1.0) - quarter;
	const Rect edge = kernel.Project(x, 0.0, yaw);
	const double missing = Missing(edge, x, 0.0, yaw);
	if (edge.result != 0u || missing > 1.0) {
		std::printf("BUG clodvox-F2: expected the traced rectangle to hold the cube's projection, got pixels %d..%d (result %u) that leave out %.1f pixels of it\n", edge.minX,
			edge.maxX, edge.result, missing);
		return 1;
	}
	return 0;
}

int PixelCount() {
	const std::string source = ReadText(VOXEL_RASTER_SHADER);
	Gpu gpu;
	const std::string body = Between(source, "uint VoxelRasterPackPixelDims(", "struct VoxelRasterVoxelSetup") +
		"[numthreads(1, 1, 1)] void CSMain()\n"
		"{\n"
		"    RWStructuredBuffer<uint> output = ResourceDescriptorHeap[" + std::to_string(Gpu::Uav(kOutput)) + "u];\n"
		"    output[0] = VoxelRasterUnpackPixelCount(VoxelRasterPackPixelDims(UintRootConstant0, UintRootConstant1));\n"
		"}\n";
	const auto pipeline = gpu.Compile("clodvox_pixel_count", "CSMain", body, {});
	gpu.MakeWords(kOutput, 1u);
	const auto count = [&](uint32_t width, uint32_t height) {
		std::array<uint32_t, kRootConstants> constants{};
		constants[0] = width;
		constants[1] = height;
		gpu.Run(pipeline.Get(), constants, { 1u, 1u, 1u });
		return gpu.Read(kOutput)[0];
	};
	if (count(100u, 100u) != 10'000u) {
		std::puts("CONTROL FAILED: a rectangle of 100 x 100 pixels has 10000");
		return 2;
	}
	std::puts("CONTROL ok");
	const uint32_t square = count(256u, 256u), screen = count(1920u, 1080u);
	if (square != 65'536u || screen != 2'073'600u) {
		std::printf("BUG clodvox-F3: expected 65536 pixels for 256 x 256 and 2073600 for 1920 x 1080, got %u and %u\n", square, screen);
		return 1;
	}
	return 0;
}

} // namespace

int main(int argc, char** argv) {
	const std::string name = argc == 2 ? argv[1] : "";
	int result = 2;
	try {
		if (name == "F2") result = SphereBounds();
		else if (name == "F3") result = PixelCount();
		else std::puts("usage: clodvox6_voxel_raster_bounds <F2|F3>");
	} catch (const std::exception& e) {
		std::printf("setup threw: %s\n", e.what());
	}
	std::fflush(stdout);
	return result;
}
