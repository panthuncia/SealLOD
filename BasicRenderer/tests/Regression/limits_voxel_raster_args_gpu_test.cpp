// The voxel raster runs one thread group per voxel work record (voxelSoftwareRaster.hlsl), and its queue holds 4,000,000
// records by default. The arguments VoxelRasterBuildDispatchArgsCS writes must keep every dimension within
// D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION (65535), and VoxelRasterGroupWork, which VoxelRasterCS gets its record from,
// must give each record to one group of that dispatch and none to the groups past the end.
// The dispatch runs only when its dimensions are valid. WARP with BR_GPU_TESTS_WARP=1. Runs from the renderer's runtime
// directory (dxcompiler.dll). Returns 0 pass, 1 bug, 2 broken control or setup.
#include <cstdio>
#include <exception>

#include "limits_args_kernel.h"

namespace {

using namespace limits_test;

constexpr uint32_t kCapacity = 4'000'000u; // CLodDefaultVisibleClusterCapacity: the queue is as long as the visible list
constexpr uint32_t kCounter = 0, kArgs = 1, kVisits = 2, kTiles = 3; // buffers

class VoxelDispatch {
public:
	VoxelDispatch() {
		const std::vector<std::wstring> includes = { STAGED_SHADERS_DIR, CLOD_ROOT_CONSTANTS_DIR };
		const std::string source = ReadText(VOXEL_RASTER_SHADER);
		const std::string shared = "#include \"ORGModuleServices/Modules/orgDispatch.hlsli\"\n#include \"clodRasterizationRootConstants.h\"\n"
								   "struct CLodVoxelRasterDispatchCommand { uint dispatchX; uint dispatchY; uint dispatchZ; };\n" +
			Between(source, "uint VoxelRasterWorkCount()", "[numthreads");
		m_build = m_gpu.Compile("VoxelRasterBuildDispatchArgsCS", "VoxelRasterBuildDispatchArgsCS",
			shared + EntryPoint(source, "VoxelRasterBuildDispatchArgsCS"), includes);
		m_visit = m_gpu.Compile("VoxelRasterVisit", "CSMain",
			shared + "[numthreads(1, 1, 1)] void CSMain(uint3 group : SV_GroupID)\n"
					 "{\n"
					 "    RWStructuredBuffer<uint> visits = ResourceDescriptorHeap[" + std::to_string(Gpu::Uav(kVisits)) + "u];\n"
					 "    uint record;\n"
					 "    if (VoxelRasterGroupWork(group.xy, record)) InterlockedAdd(visits[record], 1u);\n"
					 "}\n",
			includes);
		m_gpu.MakeWords(kCounter, 1u);
		m_gpu.MakeWords(kArgs, 3u, 3u);
		m_gpu.MakeWords(kTiles, 4u, 4u); // the counts of the large cubes' tiles, which the kernel clears
	}

	Groups Build(uint32_t records) {
		m_gpu.Write(kCounter, { records });
		m_gpu.Run(m_build.Get(), Constants(), { 1u, 1u, 1u });
		const auto args = m_gpu.Read(kArgs);
		return { args[0], args[1], args[2] };
	}

	// How many of the first `records` records the dispatch does not visit exactly once.
	uint32_t Wrong(const Groups& groups, uint32_t records) {
		m_gpu.MakeWords(kVisits, kCapacity);
		m_gpu.Run(m_visit.Get(), Constants(), groups);
		return WrongVisits(m_gpu.Read(kVisits), records);
	}

private:
	static std::array<uint32_t, kRootConstants> Constants() {
		// clodRasterizationRootConstants.h: CLOD_RASTER_VOXEL_*.
		std::array<uint32_t, kRootConstants> constants{};
		constants[15] = Gpu::Srv(kCounter); // WORK_COUNTER_DESCRIPTOR_INDEX
		constants[16] = Gpu::Uav(kArgs); // INDIRECT_ARGS_DESCRIPTOR_INDEX
		constants[17] = kCapacity;
		constants[19] = Gpu::Uav(kTiles); // TILES_DESCRIPTOR_INDEX
		return constants;
	}

	Gpu m_gpu;
	ComPtr<ID3D12PipelineState> m_build, m_visit;
};

int Run() {
	VoxelDispatch dispatch;
	const Groups few = dispatch.Build(1000u);
	if (!Valid(few, 1000u, 1u) || few.x * few.y * few.z != 1000u) {
		std::printf("CONTROL broken: 1000 records gave %u x %u x %u groups, expected 1000\n", few.x, few.y, few.z);
		return 2;
	}
	if (const uint32_t wrong = dispatch.Wrong(few, 1000u)) {
		std::printf("CONTROL broken: %u of 1000 records were not visited once\n", wrong);
		return 2;
	}
	std::puts("CONTROL ok");
	// Past one row, and an overflowed counter: the queue is full then.
	for (const uint32_t counted : { 100'000u, kCapacity + 5000u }) {
		const uint32_t records = counted < kCapacity ? counted : kCapacity;
		const Groups many = dispatch.Build(counted);
		if (!Valid(many, records, 1u)) {
			std::printf("BUG limits-2: expected at most %u groups in each dimension that cover %u records, got %u x %u x %u\n", kMaxGroups, records, many.x,
				many.y, many.z);
			return 1;
		}
		if (const uint32_t wrong = dispatch.Wrong(many, records)) {
			std::printf("BUG limits-2: expected each of %u records visited once, got %u that are not\n", records, wrong);
			return 1;
		}
	}
	std::puts("PASS limits-2");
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
