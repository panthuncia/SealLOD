#pragma once

// The demo's record list provider "demo.splats" (docs/material/Materials_Overhaul_Plan.md §11.5, OP9.2): a world-planar list of
// splat records over the demo's ground near the origin, each holding a texture handle from data. Demo-only, like the example
// providers' binding: only the demo links it (BasicRenderer::DemoSplatsPlugin), and only with BR_DEMO_SPLATS=1.
//
// The provider (its library is a string here, registered with the materials registry before anything compiles):
//   demo.splats   Resource view, world-planar, records "tex:filename, tint:color3, scale:float" (stride 2 rows: tex in row 0,
//                 tint and scale in row 1), resource set demo.splats, export DemoSplats::Records, state DemoSplats::State.
// The region: x, z in [-8, 8] m (Y up), uv = ((x + 8) / 16, (z + 8) / 16), in a kGridX x kGridY grid of 4 m tiles (cell
// index = cell.y * kGridX + cell.x, cell.y along +z). Tiles hold 0 to 3 records (kTileCounts); record k (in tile order) reads
// texture k % 4 (3: no texture), tint k % 6 and scale k % 3 of the tables in BrDemoSplats.cpp.
// The resources (persistent, written by the upload pass when their contents change):
//   DemoSplats::Records  StructuredBuffer<uint4>: rows [0, cells) the headers (first record row, count, 0, 0), then the records
//   DemoSplats::State    StructuredBuffer<uint4>, 4 rows: [0].x 1 while available; [1], [2] the planar rows U, V (float bits);
//                        [3].xy the grid
// Textures: up to kMaxTextures files a script names (SetBrDemoSplatsTextures), loaded with every mip resident (not streamed:
// streaming id 0). A record whose texture is not loaded yet, or that names none, writes no texture (0xFFFFFFFF): the image node
// reads its default. A script waits for uploaded_textures_ready == textures (BrDemoSplatsState) before it captures.

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace org::modules { class IModuleHost; }
namespace br::pipeline { class PipelineRecipe; }

namespace br::demo_splats {

	inline constexpr std::string_view kProvider = "demo.splats";
	inline constexpr std::string_view kResources = "demo.splats";
	inline constexpr std::string_view kRecordsExport = "DemoSplats::Records";
	inline constexpr std::string_view kStateExport = "DemoSplats::State";
	inline constexpr std::string_view kRecordSchema = "tex:filename, tint:color3, scale:float";
	inline constexpr uint32_t kGridX = 4, kGridY = 4;
	inline constexpr float kRegionMin = -8.0f, kRegionSize = 16.0f;
	inline constexpr uint32_t kMaxTextures = 3;

	inline constexpr std::string_view kPassExtensionId = "DemoSplats";
	inline constexpr std::string_view kExportsExtensionId = "DemoSplats.Exports";

	// Registers the resource set's resources, then the provider library. Once, before anything compiles; true when registered.
	bool RegisterBrDemoSplats(std::string* error = nullptr);
	bool BrDemoSplatsRegistered();

	// The upload pass (kPassExtensionId: the visibility epoch, before CLod streaming's frame head) and the exports' provider
	// (kExportsExtensionId: every frame graph, so the path tracer has them). Both stay in path-traced recipes.
	void AddBrDemoSplatsExtensions(br::pipeline::PipelineRecipe& recipe);

	// The state's [0].x: false makes every read of the list empty (count 0, the defaults).
	void SetBrDemoSplatsAvailable(bool available);
	// Requests and loads the textures records index (at most kMaxTextures; more throw). The extensions' resources own them;
	// before the first graph has made those, the textures wait for them.
	void SetBrDemoSplatsTextures(const std::vector<std::filesystem::path>& files);

	struct BrDemoSplatsStatus {
		bool registered = false;
		bool available = false;
		uint32_t tiles = 0, emptyTiles = 0, records = 0, strideRows = 0;
		uint32_t textures = 0, texturesReady = 0;
		// What the last upload wrote: the uploads so far, its availability and the textures it held handles of.
		uint64_t uploads = 0;
		bool uploadedAvailable = false;
		uint32_t uploadedTexturesReady = 0;
		std::vector<std::string> textureStates; // per texture, for diagnostics
	};
	BrDemoSplatsStatus BrDemoSplatsState();

} // namespace br::demo_splats
