#pragma once

// Deferred dispatch classification (docs/material/Slab_Implementation_Plan.md P4.2; shaders/slabTileClassify.hlsl states
// the buffers' layout). Reset, classify and finalize run before DeferredShadingPass when BR_SLAB_DEFERRED_DISPATCH selects
// tiles (1), pixels (2) or pixels over the grid (3, the default); 0 keeps one dispatch over the screen with a branch per
// pixel. 3 classifies as 2, but shades the simple class over the whole screen in raster order (skipping complex pixels)
// rather than from the tile list, so it keeps the grid's spatial locality (docs/material/Slab_Implementation_Plan.md P4.2).
// Pixels modes list the complex pixels by lighting class (storage layout 7, plan §6.3): small and general, each shaded by its
// own permutation (docs/material/Materials_Renderer_Storage.md); the general class's 4-closure pixels (compiled programs) have
// a third list and permutation (docs/material/Materials_Program_Bins.md). The small list is the pixels of at most two closures without
// a closure extension, whose permutation leaves the extension code out (D176); with extensions, the pixels of one closure have a fourth
// list, shaded by the general permutation sized for one closure (D133), and those of two a fifth, shaded by the small class with the
// extension code.

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <stdexcept>

#include <DirectXMath.h>

#include "BuiltinResources.h"
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include "BasicRenderer/Extensions/RenderContext.h"
#include "Pipeline/PassSupport/RecordHelpers.h"
#include "Pipeline/PassSupport/PassRevision.h"
#include "Runtime/Settings/SettingsManager.h"
#include <ORGMaterials/Materials.h>

namespace br::render::slab_tiles {

	enum class DeferredDispatch : uint32_t { Grid = 0, Tiles = 1, Pixels = 2, PixelsGrid = 3 };

	// Read when the graph is built.
	inline DeferredDispatch ReadDeferredDispatch() {
		const char* value = std::getenv("BR_SLAB_DEFERRED_DISPATCH");
		if (!value) return DeferredDispatch::PixelsGrid;
		const int mode = std::atoi(value);
		return mode == 0 ? DeferredDispatch::Grid : mode == 1 ? DeferredDispatch::Tiles : mode == 2 ? DeferredDispatch::Pixels : DeferredDispatch::PixelsGrid;
	}

	inline constexpr uint32_t kTileSize = 8;
	inline constexpr uint32_t kArgsUints = 42;
	// Byte offsets of the dispatches in Builtin::SlabTiles::TileArgs.
	inline constexpr uint64_t kComplexTilesArgsOffset = 0;
	inline constexpr uint64_t kSimpleTilesArgsOffset = 12;
	inline constexpr uint64_t kSmallPixelsArgsOffset = 24;
	inline constexpr uint64_t kGeneralPixelsArgsOffset = 40;
	inline constexpr uint64_t kGeneral4PixelsArgsOffset = 56;
	inline constexpr uint64_t kSinglePixelsArgsOffset = 72; // the pixels of one closure with extensions (D133)
	inline constexpr uint64_t kSubsurfacePixelsArgsOffset = 88; // every SUBSURFACE pixel, any class (OP10.8)
	inline constexpr uint64_t kSmallExtendedPixelsArgsOffset = 104; // the pixels of two closures with extensions (D176)
	inline constexpr uint64_t kGeneralExtendedPixelsArgsOffset = 120; // the pixels of 3 closures with extensions
	inline constexpr uint64_t kGeneral4ExtendedPixelsArgsOffset = 136; // the pixels of 4 closures with extensions
	inline constexpr uint64_t kPlainSinglePixelsArgsOffset = 152; // the complex pixels of one closure without extensions (an F90 of its own)

	inline DirectX::XMUINT2 TileGrid(DirectX::XMUINT2 resolution) {
		return { (resolution.x + kTileSize - 1) / kTileSize, (resolution.y + kTileSize - 1) / kTileSize };
	}

	// Each pixel list holds every pixel, rounded up to the 64-pixel groups it is padded to: the small list from 0, the general
	// list from this base, the general4 list from twice it, the single list from three times it, the subsurface list (OP10.8: the
	// subsurface passes' pixels, any class) from four times it. The small extended list fills the small list's region down from this
	// base: no pixel is in both, and the 64 extra entries hold the second list's padding. The general extended
	// list fills the general4 list's region in the same way, and the general4 extended list the single list's, and
	// the plain single list the general list's.
	inline uint32_t GeneralPixelListBase(uint32_t tiles) {
		return tiles * kTileSize * kTileSize + 64;
	}

	inline std::shared_ptr<org::Buffer> MakeBuffer(uint32_t count, const char* name) {
		auto buffer = org::Buffer::CreateUnmaterializedStructuredBuffer(rhi::ContentLifetime::Transient, count, sizeof(uint32_t), true, false, false, rhi::HeapType::DeviceLocal);
		buffer->SetAllowAlias(true);
		buffer->SetName(name);
		org::memory::SetResourceUsageHint(*buffer, "Slab Tile Classification");
		return buffer;
	}

	inline void RegisterResources(org::RenderGraph* graph) {
		const auto resolution = SettingsManager::GetInstance().getSettingGetter<DirectX::XMUINT2>("renderResolution")();
		const auto grid = TileGrid(resolution);
		const uint32_t tiles = std::max(grid.x * grid.y, 1u);
		graph->RegisterResource(Builtin::SlabTiles::TileArgs, MakeBuffer(kArgsUints, "Slab::TileArgs"));
		graph->RegisterResource(Builtin::SlabTiles::TileList, MakeBuffer(2 * tiles, "Slab::TileList"));
		// The small, the general, the general4, the single and the subsurface pixel lists (GeneralPixelListBase).
		graph->RegisterResource(Builtin::SlabTiles::PixelList, MakeBuffer(5 * GeneralPixelListBase(tiles), "Slab::PixelList"));
	}

	struct PipelineBindings {
		br::PipelineState pipeline;
	};

	class ResetPass : public org::TypedRenderGraphPass<ResetPass, org::EmptyPassFrameData, PipelineBindings> {
	public:
		PipelineBindings Declare(org::PassBuilder& builder) {
			builder.PreferQueue(org::QueueKind::Compute);
			builder.UnorderedAccess(Builtin::SlabTiles::TileArgs);
			return { br::render::DeclarePipeline(br::render::ComputePipeline(L"shaders/slabTileClassify.hlsl", L"SlabTileResetCS", "SlabTileResetPSO")) };
		}
		static void Record(const PipelineBindings& bindings, org::PassRecordContext& context) {
			br::render::DispatchCompute(context, bindings.pipeline, {}, 1);
		}
	};

	struct ClassifyFrame {
		DeferredDispatch mode = DeferredDispatch::Tiles;
		uint32_t groupsX = 0, groupsY = 0;
		bool operator==(const ClassifyFrame&) const = default;
	};

	class ClassifyPass : public org::TypedRenderGraphPass<ClassifyPass, ClassifyFrame, PipelineBindings> {
	public:
		explicit ClassifyPass(DeferredDispatch mode) : m_mode(mode) {}
		PipelineBindings Declare(org::PassBuilder& builder) {
			builder.PreferQueue(org::QueueKind::Compute);
			builder.ShaderResource(Builtin::Surface::SlabHeader);
			builder.UnorderedAccess(Builtin::SlabTiles::TileArgs, Builtin::SlabTiles::TileList, Builtin::SlabTiles::PixelList);
			builder.ConstantBuffer(Builtin::PerFrameBuffer);
			m_pipeline = br::render::DeclarePipeline(br::render::ComputePipeline(L"shaders/slabTileClassify.hlsl", L"SlabTileClassifyCS", "SlabTileClassifyPSO"));
			return { m_pipeline };
		}
		void TakeFrameValues(const org::UpdateExecutionContext& execution) override {
			const auto* update = execution.hostData ? execution.hostData->Get<UpdateContext>() : nullptr;
			const auto* render = execution.hostData ? execution.hostData->Get<RenderContext>() : nullptr;
			if (!update && !render) return;
			const auto grid = TileGrid(update ? update->renderResolution : render->renderResolution);
			m_frame = { m_mode, grid.x, grid.y };
		}
		void Revision(std::vector<uint64_t>& out) const {
			out.push_back(static_cast<uint64_t>(m_frame.mode));
			out.push_back((uint64_t(m_frame.groupsX) << 32u) | m_frame.groupsY);
			br::render::AppendPipelineRevision(out, m_pipeline);
		}
		ClassifyFrame Prepare(const PipelineBindings&, const org::PassPrepareContext&) const { return m_frame; }
		static void Record(const PipelineBindings& bindings, const ClassifyFrame& frame, org::PassRecordContext& context) {
			br::render::MiscConstants constants{};
			// The shader's modes: 1 tiles, 2 pixels (PixelsGrid classifies as pixels).
			constants[0] = frame.mode == DeferredDispatch::Tiles ? 1u : 2u;
			constants[1] = frame.groupsX * frame.groupsY;
			constants[2] = GeneralPixelListBase(frame.groupsX * frame.groupsY);
			br::render::DispatchCompute(context, bindings.pipeline, constants, frame.groupsX, frame.groupsY);
		}

	private:
		DeferredDispatch m_mode;
		ClassifyFrame m_frame{};
		br::PipelineState m_pipeline;
	};

	struct FinalizeFrame {
		uint32_t generalBase = 0;
		bool operator==(const FinalizeFrame&) const = default;
	};

	class FinalizePass : public org::TypedRenderGraphPass<FinalizePass, FinalizeFrame, PipelineBindings> {
	public:
		PipelineBindings Declare(org::PassBuilder& builder) {
			builder.PreferQueue(org::QueueKind::Compute);
			builder.UnorderedAccess(Builtin::SlabTiles::TileArgs, Builtin::SlabTiles::PixelList);
			m_pipeline = br::render::DeclarePipeline(br::render::ComputePipeline(L"shaders/slabTileClassify.hlsl", L"SlabTileFinalizeCS", "SlabTileFinalizePSO"));
			return { m_pipeline };
		}
		void TakeFrameValues(const org::UpdateExecutionContext& execution) override {
			const auto* update = execution.hostData ? execution.hostData->Get<UpdateContext>() : nullptr;
			const auto* render = execution.hostData ? execution.hostData->Get<RenderContext>() : nullptr;
			if (!update && !render) return;
			const auto grid = TileGrid(update ? update->renderResolution : render->renderResolution);
			m_frame = { GeneralPixelListBase(grid.x * grid.y) };
		}
		void Revision(std::vector<uint64_t>& out) const {
			out.push_back(m_frame.generalBase);
			br::render::AppendPipelineRevision(out, m_pipeline);
		}
		FinalizeFrame Prepare(const PipelineBindings&, const org::PassPrepareContext&) const { return m_frame; }
		static void Record(const PipelineBindings& bindings, const FinalizeFrame& frame, org::PassRecordContext& context) {
			br::render::MiscConstants constants{};
			constants[0] = frame.generalBase;
			br::render::DispatchCompute(context, bindings.pipeline, constants, 1);
		}

	private:
		FinalizeFrame m_frame{};
		br::PipelineState m_pipeline;
	};

} // namespace br::render::slab_tiles
