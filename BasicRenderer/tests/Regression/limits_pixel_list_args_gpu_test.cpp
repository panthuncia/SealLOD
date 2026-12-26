// The deferred classification's lists and the dispatches over them, at 3840 x 2160. SlabTileFinalizeCS (slabTileClassify.hlsl)
// writes a dispatch per list, in groups of 64 pixels or of a tile, and DeferredPixel (deferred.hlsl) finds a thread's pixel.
// A list may hold the whole screen, so the arguments must keep every dimension within
// D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION (65535), and the dispatch they make must shade each listed pixel once.
// The dispatch runs only when its dimensions are valid. WARP with BR_GPU_TESTS_WARP=1. Runs from the renderer's runtime
// directory (dxcompiler.dll). Returns 0 pass, 1 bug, 2 broken control or setup.
#include <cstdio>
#include <exception>

#include "limits_args_kernel.h"

namespace {

using namespace limits_test;

constexpr uint32_t kWidth = 3840, kHeight = 2160, kPixels = kWidth * kHeight, kTiles = kPixels / 64u;
constexpr uint32_t kArgsUints = 42;
constexpr uint32_t kSmallList = 0, kSmallExtendedList = 5; // SLAB_LIST_*: they share a region, from its two ends
constexpr uint32_t kArgs = 0, kPixelList = 1, kTileList = 2, kVisits = 3; // buffers

std::string Prelude(bool writes) {
	const auto slot = [&](uint32_t buffer) { return std::to_string(writes ? Gpu::Uav(buffer) : Gpu::Srv(buffer)) + "u"; };
	return "#define ResourceDescriptorIndex(x) x\n"
		   "#define GetRootDeferredTileListBase() UintRootConstant29\n"
		   "namespace Builtin { namespace SlabTiles { static const uint TileArgs = " + slot(kArgs) + "; static const uint PixelList = " +
		slot(kPixelList) + "; static const uint TileList = " + slot(kTileList) + "; } }\n#include \"include/slabPixelLists.hlsli\"\n";
}

class Lists {
public:
	Lists() {
		const std::vector<std::wstring> includes = { BR_SHADERS_DIR, STAGED_SHADERS_DIR };
		const std::string classify = ReadText(SLAB_TILE_CLASSIFY_SHADER);
		m_finalize = m_gpu.Compile("SlabTileFinalizeCS", "SlabTileFinalizeCS",
			Prelude(true) + Between(classify, "#define SLAB_TILE_ARGS_UINTS", "groupshared") + EntryPoint(classify, "SlabTileFinalizeCS"), includes);
		// Entry i of list c0 is pixel c2 + i, where the classification puts it.
		m_fill = m_gpu.Compile("FillPixelList", "CSMain",
			Prelude(true) + "[numthreads(64, 1, 1)] void CSMain(uint3 id : SV_DispatchThreadID)\n"
							"{\n"
							"    RWStructuredBuffer<uint> entries = ResourceDescriptorHeap[Builtin::SlabTiles::PixelList];\n"
							"    const uint i = id.x + id.y * 262144u;\n"
							"    const uint pixel = UintRootConstant2 + i;\n"
							"    if (i < UintRootConstant1) entries[SlabListEntry(UintRootConstant0, UintRootConstant29, i)] = (pixel % 3840u) | ((pixel / 3840u) << 16u);\n"
							"}\n",
			includes);
		const std::string deferred = ReadText(DEFERRED_SHADER);
		const auto shade = [&](const char* name, const char* variant) {
			return m_gpu.Compile(name, "CSMain",
				variant + Prelude(false) + Between(deferred, "#if DEFERRED_DISPATCH != 0", "[numthreads") +
					"\n[numthreads(8, 8, 1)] void CSMain(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID, uint3 slot : SV_GroupThreadID)\n"
					"{\n"
					"    RWStructuredBuffer<uint> visits = ResourceDescriptorHeap[" + std::to_string(Gpu::Uav(kVisits)) + "u];\n"
					"    uint2 pixel;\n"
					"    if (DeferredPixel(id, group, slot, pixel)) InterlockedAdd(visits[pixel.y * 3840u + pixel.x], 1u);\n"
					"}\n",
				includes);
		};
		m_shadeSmall = shade("DeferredSmall", "#define DEFERRED_DISPATCH 2\n#define DEFERRED_FORM_CLASS 3\n");
		m_shadeSmallExtended = shade("DeferredSmallExtended", "#define DEFERRED_DISPATCH 2\n#define DEFERRED_FORM_CLASS 7\n");
		m_shadeTiles = shade("DeferredTiles", "#define DEFERRED_DISPATCH 1\n");
		m_gpu.MakeWords(kArgs, kArgsUints);
		m_gpu.MakeWords(kPixelList, 16u + kPixels); // the header and the region of the two lists
		m_gpu.MakeWords(kTileList, 2u * kTiles);
		std::vector<uint32_t> tiles(kTiles);
		for (uint32_t i = 0; i < kTiles; ++i) tiles[i] = (i % (kWidth / 8u)) | ((i / (kWidth / 8u)) << 16u);
		m_gpu.Write(kTileList, tiles);
	}

	// The dispatches for lists of these lengths, as the classification leaves them.
	void Finalize(uint32_t smallCount, uint32_t smallExtended, uint32_t tiles) {
		std::vector<uint32_t> args(kArgsUints, 0u);
		args[0] = tiles;
		args[1] = args[2] = args[4] = args[5] = 1u; // as SlabTileResetCS has them
		for (uint32_t list = 0; list < 9u; ++list) args[ListArgs(list) + 1u] = args[ListArgs(list) + 2u] = 1u;
		args[ListArgs(kSmallList) + 3u] = smallCount;
		args[ListArgs(kSmallExtendedList) + 3u] = smallExtended;
		m_gpu.Write(kArgs, args);
		m_gpu.Run(m_finalize.Get(), Constants(), { 1u, 1u, 1u });
		m_args = m_gpu.Read(kArgs);
		m_small = smallCount;
		m_smallExtended = smallExtended;
	}

	Groups Small() const { return At(ListArgs(kSmallList)); }
	Groups SmallExtended() const { return At(ListArgs(kSmallExtendedList)); }
	Groups Tiles() const { return At(0u); }

	// How many pixels the two pixel lists' dispatches do not shade exactly once.
	uint32_t WrongPixels() {
		m_gpu.MakeWords(kVisits, kPixels);
		Fill(kSmallList, m_small, 0u);
		Fill(kSmallExtendedList, m_smallExtended, m_small);
		m_gpu.Run(m_shadeSmall.Get(), Constants(), Small());
		m_gpu.Run(m_shadeSmallExtended.Get(), Constants(), SmallExtended());
		return WrongVisits(m_gpu.Read(kVisits), m_small + m_smallExtended);
	}

	uint32_t WrongTilePixels() {
		m_gpu.MakeWords(kVisits, kPixels);
		auto constants = Constants();
		constants[29] = 0u; // the complex tiles' place in the tile list
		m_gpu.Run(m_shadeTiles.Get(), constants, Tiles());
		return WrongVisits(m_gpu.Read(kVisits), kPixels);
	}

private:
	static uint32_t ListArgs(uint32_t list) { return 6u + 4u * list; }
	Groups At(uint32_t word) const { return { m_args[word], m_args[word + 1u], m_args[word + 2u] }; }
	static std::array<uint32_t, kRootConstants> Constants() {
		std::array<uint32_t, kRootConstants> constants{};
		constants[29] = kPixels; // GeneralPixelListBase
		return constants;
	}
	void Fill(uint32_t list, uint32_t count, uint32_t firstPixel) {
		auto constants = Constants();
		constants[0] = list;
		constants[1] = count;
		constants[2] = firstPixel;
		m_gpu.Run(m_fill.Get(), constants, { 4096u, kPixels / 262144u + 1u, 1u });
	}

	Gpu m_gpu;
	ComPtr<ID3D12PipelineState> m_finalize, m_fill, m_shadeSmall, m_shadeSmallExtended, m_shadeTiles;
	std::vector<uint32_t> m_args;
	uint32_t m_small = 0, m_smallExtended = 0;
};

int Run() {
	Lists lists;
	lists.Finalize(1000u, 37u, 0u);
	const Groups few = lists.Small(), fewer = lists.SmallExtended();
	if (!Valid(few, 1000u, 64u) || few.x * few.y * few.z != 16u || !Valid(fewer, 37u, 64u) || fewer.x * fewer.y * fewer.z != 1u) {
		std::printf("CONTROL broken: 1000 and 37 pixels gave %u x %u x %u and %u x %u x %u groups, expected 16 and 1\n", few.x, few.y, few.z, fewer.x,
			fewer.y, fewer.z);
		return 2;
	}
	if (const uint32_t wrong = lists.WrongPixels()) {
		std::printf("CONTROL broken: %u pixels of two short lists were not shaded once\n", wrong);
		return 2;
	}
	std::puts("CONTROL ok");

	// The whole screen: all but 37 pixels in one list, those in the list at the other end of its region.
	constexpr uint32_t kMost = kPixels - 37u;
	lists.Finalize(kMost, 37u, kTiles);
	const Groups screen = lists.Small(), tiles = lists.Tiles();
	bool failed = false;
	if (!Valid(screen, kMost, 64u)) {
		std::printf("BUG limits-1: expected at most %u groups in each dimension that cover %u pixels, got %u x %u x %u\n", kMaxGroups, kMost, screen.x,
			screen.y, screen.z);
		failed = true;
	} else if (const uint32_t wrong = lists.WrongPixels()) {
		std::printf("BUG limits-1: expected each of %u listed pixels shaded once, got %u that are not\n", kPixels, wrong);
		failed = true;
	}
	if (!Valid(tiles, kTiles, 1u)) {
		std::printf("BUG limits-1: expected at most %u groups in each dimension that cover %u tiles, got %u x %u x %u\n", kMaxGroups, kTiles, tiles.x,
			tiles.y, tiles.z);
		failed = true;
	} else if (const uint32_t wrong = lists.WrongTilePixels()) {
		std::printf("BUG limits-1: expected each pixel of %u listed tiles shaded once, got %u that are not\n", kTiles, wrong);
		failed = true;
	}
	if (failed) return 1;
	std::puts("PASS limits-1");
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
