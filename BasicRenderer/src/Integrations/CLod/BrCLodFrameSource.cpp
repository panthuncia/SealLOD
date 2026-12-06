#include "Integrations/CLod/BrCLodFrameSource.h"

#include <algorithm>
#include <cassert>
#include <memory>
#include <mutex>
#include <span>
#include <utility>
#include <vector>

// RenderContext.h defines MaterialRasterFlags (UpdateContext::preparedRasterBucketFlags); BrCLodSceneInputs.h the published
// indirect state.
#include "BasicRenderer/Extensions/RenderContext.h"
#include "Runtime/Frame/RendererFrameInputs.h"
#include "Runtime/GraphIntegration/FrameBuild.h"
#include "Runtime/Settings/SettingsManager.h"
#include "BasicRenderer/Streaming/ViewStateArtifacts.h"
#include "Integrations/CLod/BrCLodSceneInputs.h"
#include "Integrations/CLod/Publication/GeometryResidencyStateArtifacts.h"

namespace br::render {

	namespace {

		// A view family's CLod views, converted once and shared by every frame of the family (a family is immutable). A family's
		// conversion is kept while the family lives; an entry whose family is gone is dropped on the next lookup.
		struct CLodFrameViewsCache {
			struct Entry {
				std::weak_ptr<const PreparedViewFamilyState> family;
				std::shared_ptr<const std::vector<clod::CLodViewInput>> views;
			};
			// More than the frames in flight and the staged stand-ins together; the oldest goes first past it.
			static constexpr size_t kMaxEntries = 16u;
			std::mutex mutex;
			std::vector<Entry> entries;
		};

		CLodFrameViewsCache& FrameViewsCache() {
			static CLodFrameViewsCache cache;
			return cache;
		}

		// The converted views of a view family (empty for none). Thread-safe.
		clod::CLodFrameViews CLodViewsOf(const std::shared_ptr<const PreparedViewFamilyState>& family) {
			if (!family || family->views.empty()) return {};
			auto& cache = FrameViewsCache();
			std::lock_guard lock(cache.mutex);
			std::erase_if(cache.entries, [](const CLodFrameViewsCache::Entry& entry) { return entry.family.expired(); });
			for (const auto& entry : cache.entries)
				if (entry.family.lock() == family) return clod::CLodFrameViews(entry.views);
			auto views = std::make_shared<const std::vector<clod::CLodViewInput>>(MakeCLodViewInputs(family->views));
			if (cache.entries.size() >= CLodFrameViewsCache::kMaxEntries) cache.entries.erase(cache.entries.begin());
			cache.entries.push_back({family, views});
			return clod::CLodFrameViews(std::move(views));
		}

	} // namespace

	static_assert(static_cast<uint32_t>(clod::CLodShadowingMode::None) == static_cast<uint32_t>(ShadowingMode::None));
	static_assert(static_cast<uint32_t>(clod::CLodShadowingMode::VirtualShadowMaps) == static_cast<uint32_t>(ShadowingMode::VirtualShadowMaps));
	static_assert(static_cast<uint32_t>(clod::CLodShadowingMode::StochasticRayTraced) == static_cast<uint32_t>(ShadowingMode::StochasticRayTraced));
	static_assert(clod::kCLodNotStaged == UINT32_MAX, "UpdateContext::stagedRun's unstaged value");

	namespace {

		// The renderer makes both contexts of a frame from the same values (RendererFrameInputs, the staged stand-ins), and CLod's
		// passes read some of these from one and some from the other. The frame takes them from the update.
		void CheckRenderAgreement(const UpdateContext& update, const RenderContext& render) {
			assert(update.frameNumber == render.frameNumber);
			assert(update.frameSlot == render.frameSlot);
			assert(update.viewFamily == render.viewFamily);
			assert(update.publishedRendererState == render.publishedRendererState);
			assert(update.preparedRasterBucketCount == render.preparedRasterBucketCount);
			assert(update.preparedRasterBucketFlags == render.preparedRasterBucketFlags);
			(void)update;
			(void)render;
		}

	} // namespace

	std::shared_ptr<const clod::CLodFrame> MakeBrCLodFrame(const UpdateContext& update, std::shared_ptr<const void> owner) {
		auto frame = std::make_shared<clod::CLodFrame>();

		auto& scalars = frame->scalars;
		scalars.frameNumber = update.frameNumber;
		scalars.frameSlot = update.frameSlot;
		scalars.deltaTime = update.deltaTime;
		scalars.renderSize = {update.renderResolution.x, update.renderResolution.y};
		scalars.outputSize = {update.outputResolution.x, update.outputResolution.y};
		scalars.primaryViewId = update.primaryViewID;
		scalars.hasPrimaryView = update.hasPrimaryCamera;

		frame->stagedRun = update.stagedRun;
		frame->views = CLodViewsOf(update.viewFamily);
		frame->viewCameraBufferSize = update.ViewCameraBufferSize();

		frame->rasterBucketCount = update.preparedRasterBucketCount;
		if (owner) {
			frame->rasterBucketFlags = std::span<const MaterialRasterFlags>(update.preparedRasterBucketFlags);
			frame->hostOwner = std::move(owner);
		} else {
			// Nothing keeps the update alive past this call: the frame keeps a copy of the flags instead.
			auto flags = std::make_shared<const std::vector<MaterialRasterFlags>>(update.preparedRasterBucketFlags);
			frame->rasterBucketFlags = std::span<const MaterialRasterFlags>(*flags);
			frame->hostOwner = std::move(flags);
		}

		frame->hostPipelineFlags = update.globalPSOFlags;
		frame->debugMode = update.outputType;
		frame->shadowingMode = static_cast<clod::CLodShadowingMode>(update.lighting.shadowingMode);
		frame->punctualLights = update.lighting.punctualLightingEnabled;
		frame->deformationShadowRadius = update.proceduralWind.outerRadius;

		if (const auto& tables = update.lightTables) {
			auto lights = std::make_shared<clod::CLodShadowLights>();
			lights->directional.reserve(tables->directionalShadows.size());
			for (const auto& light : tables->directionalShadows) {
				clod::CLodDirectionalShadowLight& out = lights->directional.emplace_back();
				out.direction[0] = light.direction.x;
				out.direction[1] = light.direction.y;
				out.direction[2] = light.direction.z;
				out.viewIds = light.viewIDs;
			}
			lights->local.reserve(tables->localShadows.size());
			for (const auto& light : tables->localShadows)
				lights->local.push_back({light.lightIndex, light.firstFace, light.viewIDs});
			frame->shadowLights = std::move(lights);
		}

		const auto& published = update.publishedRendererState;
		frame->scene = std::make_shared<const BrCLodSceneSource>(published);
		if (published) {
			if (const auto residency = published->geometryResidency.payload.Get<PublishedGeometryResidencyState>())
				frame->publishedTraversalDepth = residency->maxTraversalDepth;
			frame->drawListIdentity = published->indirectWorkloads.payload.Get<PublishedIndirectState>().get();
		}

		const auto heap = update.textureDescriptorHeap.GetHandle();
		frame->hostResourceHeap = {heap.index, heap.generation};
		frame->hostPublication = published;
		return frame;
	}

	std::shared_ptr<const clod::CLodFrame> BrCLodFrameSource::ReadFrame(const org::IHostExecutionData* hostData) const {
		if (!hostData) return nullptr;
		if (const auto* inputs = hostData->Get<RendererFrameInputs>()) return FrameOf(inputs->Update(), inputs->Render().get());
		// Host data that does not own its update the way the renderer's does: a frame a read already made, else one made now.
		const auto* update = hostData->Get<UpdateContext>();
		if (!update) return nullptr;
		if (const auto* render = hostData->Get<RenderContext>()) CheckRenderAgreement(*update, *render);
		if (auto cached = CachedFrameOf(*update)) return cached;
		return MakeBrCLodFrame(*update, nullptr);
	}

	std::shared_ptr<const clod::CLodFrame> BrCLodFrameSource::ReadBuildSeed() const {
		const auto* build = CurrentFrameBuild();
		return build ? FrameOf(build->inputs.lastUpdate) : nullptr;
	}

	// The render size the graph is built for. CLod variants are made and gathered inside a frame build, whose input holds the size
	// its settings snapshot also holds as renderResolution (the renderer overrides the snapshot's copy with it), so this is the value
	// the setting read returned. Outside a build, or before the build set its size, the setting as before.
	// (Moved from CLodAlphaVariant.cpp's BuildRenderResolution, which still has its own copy until it reads this.)
	clod::CLodRenderSize BrCLodFrameSource::BuildRenderSize() const {
		if (const auto* build = CurrentFrameBuild()) {
			const auto& resolution = build->inputs.renderResolution;
			if (resolution.x != 0u || resolution.y != 0u) {
				return {resolution.x, resolution.y};
			}
		}
		const auto resolution = SettingsManager::GetInstance().getSettingGetter<DirectX::XMUINT2>("renderResolution")();
		return {resolution.x, resolution.y};
	}

	std::shared_ptr<const clod::CLodFrame> BrCLodFrameSource::FrameOf(
		const std::shared_ptr<const UpdateContext>& update, const RenderContext* render) const {
		if (!update) return nullptr;
		if (render) CheckRenderAgreement(*update, *render);
		// Dropped entries are destroyed after the lock is released: a frame may hold its update's last reference.
		std::vector<Entry> dropped;
		{
			std::lock_guard lock(m_mutex);
			PruneLocked(dropped);
			for (const auto& entry : m_entries)
				if (entry.update == update.get()) return entry.frame;
		}
		// Made outside the lock: converting views takes the view cache's own lock.
		auto frame = MakeBrCLodFrame(*update, update);
		std::lock_guard lock(m_mutex);
		PruneLocked(dropped);
		// Another thread may have made it meanwhile: every reader gets the same frame.
		for (const auto& entry : m_entries)
			if (entry.update == update.get()) return entry.frame;
		if (m_entries.size() >= kMaxEntries) {
			dropped.push_back(std::move(m_entries.front()));
			m_entries.erase(m_entries.begin());
		}
		m_entries.push_back({update.get(), frame});
		return frame;
	}

	void BrCLodFrameSource::PruneLocked(std::vector<Entry>& dropped) const {
		// Only the cached frame still holds the update: its frame is over.
		const auto over = [](const Entry& entry) { return entry.frame->hostOwner.use_count() == 1; };
		for (auto& entry : m_entries)
			if (over(entry)) dropped.push_back(std::move(entry));
		std::erase_if(m_entries, [](const Entry& entry) { return !entry.frame; });
	}

	std::shared_ptr<const clod::CLodFrame> BrCLodFrameSource::CachedFrameOf(const UpdateContext& update) const {
		std::lock_guard lock(m_mutex);
		for (const auto& entry : m_entries)
			if (entry.update == &update) return entry.frame;
		return nullptr;
	}

	void BrCLodFrameSource::Release() const {
		std::vector<Entry> released;
		std::lock_guard lock(m_mutex);
		released.swap(m_entries);
	}

	void BrCLodFrameSource::ReleaseCachedFrames() const {
		Release();
		std::vector<CLodFrameViewsCache::Entry> released;
		auto& cache = FrameViewsCache();
		std::lock_guard lock(cache.mutex);
		released.swap(cache.entries);
	}

	BrCLodFrameSource& DefaultBrCLodFrameSource() {
		static BrCLodFrameSource* source = new BrCLodFrameSource();
		return *source;
	}

} // namespace br::render
