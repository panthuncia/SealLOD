#include "VirtualGeometry/GraphIntegration/CLodViewTables.h"

#include <algorithm>
#include <bit>
#include <mutex>
#include "Render/PassBuilders.h"
#include "BasicRenderer/Extensions/RenderContext.h"
#include "BasicRenderer/Streaming/ViewStateArtifacts.h"
#include "Resources/PixelBuffer.h"
#include <ORGModuleServices/Modules/PassRevision.h>
#include "VirtualGeometry/Integration/BrCLodSceneInputs.h"
#include "VirtualGeometry/Integration/BrCLodFrameSource.h"

namespace {
    // A family's conversion is kept while the family lives; an entry whose family is gone is dropped on the next lookup.
    struct CLodFrameViewsCache {
        struct Entry {
            std::weak_ptr<const br::render::PreparedViewFamilyState> family;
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
}

CLodFrameViews CLodViewsOf(const std::shared_ptr<const br::render::PreparedViewFamilyState>& family) {
    if (!family || family->views.empty()) return {};
    auto& cache = FrameViewsCache();
    std::lock_guard lock(cache.mutex);
    std::erase_if(cache.entries, [](const CLodFrameViewsCache::Entry& entry) { return entry.family.expired(); });
    for (const auto& entry : cache.entries)
        if (entry.family.lock() == family) return CLodFrameViews(entry.views);
    auto views = std::make_shared<const std::vector<clod::CLodViewInput>>(br::render::MakeCLodViewInputs(family->views));
    if (cache.entries.size() >= CLodFrameViewsCache::kMaxEntries) cache.entries.erase(cache.entries.begin());
    cache.entries.push_back({family, views});
    return CLodFrameViews(std::move(views));
}

// The frame's views come from CLodViewsOf too, so both ways give the same object.
CLodFrameViews CLodViews(const UpdateContext& context) {
    if (const auto frame = br::render::DefaultBrCLodFrameSource().CachedFrameOf(context)) return frame->views;
    return CLodViewsOf(context.viewFamily);
}

// A RenderContext is not a cache key (a frame owns its update, not its render values); the view family it shares with its update
// gives the same views.
CLodFrameViews CLodViews(const RenderContext& context) {
    return CLodViewsOf(context.viewFamily);
}

void ReleaseCLodFrameViews() {
    br::render::DefaultBrCLodFrameSource().Release();
    std::vector<CLodFrameViewsCache::Entry> released;
    {
        auto& cache = FrameViewsCache();
        std::lock_guard lock(cache.mutex);
        released.swap(cache.entries);
    }
}

CLodDeclaredViewDepthTable::CLodDeclaredViewDepthTable() : m_rows(CLodMaxViewDepthIndices) {
    for (uint32_t i = 0; i < CLodMaxViewDepthIndices; ++i) m_rows[i].cameraBufferIndex = i;
}

bool CLodDeclaredViewDepthTable::Update(std::span<const clod::CLodViewInput> views, bool useHistoryDepth) {
    std::vector<Input> inputs;
    m_withoutHistory.clear();
    std::vector<CLodViewDepthSRVIndex> rows(CLodMaxViewDepthIndices);
    for (uint32_t i = 0; i < CLodMaxViewDepthIndices; ++i) rows[i].cameraBufferIndex = i;
    for (const auto& view : views) {
        const auto camera = view.cameraBufferIndex;
        if (camera >= rows.size()) continue;
        // Depth history is this same resource, read before this frame writes it.
        const auto& depth = view.linearDepth;
        if (!depth) continue;
        if (useHistoryDepth && !view.depthHistory) m_withoutHistory.push_back(camera);
        const uint32_t slices = depth->GetNumSRVSlices();
        if (!slices) continue;
        const uint32_t requested = view.depthArrayIndex >= 0 ? static_cast<uint32_t>(view.depthArrayIndex) : 0u;
        inputs.push_back({camera, (std::min)(requested, slices - 1), depth});
    }
    const bool changed = inputs != m_inputs;
    m_inputs = std::move(inputs);
    m_rows = std::move(rows);
    return changed;
}

void CLodDeclaredViewDepthTable::Declare(org::PassBuilder& builder) {
    m_layout = org::DeclaredTableLayout<CLodViewDepthSRVIndex>(m_rows.size());
    for (const auto& input : m_inputs)
        builder.ShaderResource(input.depth, org::SrvView{UINT32_MAX, 0, input.slice},
            m_layout.Field(input.camera, &CLodViewDepthSRVIndex::linearDepthSRVIndex));
}

uint32_t CLodDeclaredViewDepthTable::Publish(const org::PassPrepareContext& preparation,
    const org::PreparedTablePublisher& publisher, const org::DeclaredTableLayout<CLodViewDepthSRVIndex>& layout) const {
    if (m_withoutHistory.empty())
        return layout.Publish(preparation, publisher, std::span<const CLodViewDepthSRVIndex>(m_rows));
    auto rows = layout.Resolve(preparation, std::span<const CLodViewDepthSRVIndex>(m_rows));
    for (const auto camera : m_withoutHistory) rows[camera].linearDepthSRVIndex = 0;
    return publisher.Publish(preparation, std::span<const CLodViewDepthSRVIndex>(rows));
}

void CLodDeclaredViewDepthTable::AppendRevision(std::vector<uint64_t>& out) const {
    out.push_back(m_inputs.size());
    for (const auto& input : m_inputs) {
        out.push_back((uint64_t{input.camera} << 32) | input.slice);
        out.push_back(reinterpret_cast<uintptr_t>(input.depth.get()));
    }
    org::modules::AppendRevisionRows(out, m_withoutHistory.data(), m_withoutHistory.size());
}

void CLodDeclaredViewRasterTable::AppendRevision(std::vector<uint64_t>& out) const {
    org::modules::AppendRevisionRows(out, m_rows.data(), m_rows.size());
    out.push_back(m_inputs.size() | (m_bindVisibility ? 1ull << 63 : 0ull));
    for (const auto& input : m_inputs) {
        out.push_back(input.camera);
        out.push_back(reinterpret_cast<uintptr_t>(input.visibility.get()));
    }
}

std::vector<CLodViewRasterInfo> BuildCLodVisibilityViewRasterInfoRows(
    std::span<const clod::CLodViewInput> views,
    uint32_t viewCount, CLodRasterOutputKind outputKind) {
    std::vector<CLodViewRasterInfo> rows(viewCount);
    const bool virtualShadow = outputKind == CLodRasterOutputKind::VirtualShadow;
    const auto virtualResolution = virtualShadow ? CLodVirtualShadowBuildRuntimeResolutionConfig().virtualResolution : 0u;
    for (const auto& view : views) {
        const auto camera = view.cameraBufferIndex;
        if (camera >= rows.size()) continue;
        auto& info = rows[camera];
        info.scissorMinX = 0;
        info.scissorMinY = 0;
        if (virtualShadow) {
            if (view.IsShadow()) {
                info.scissorMaxX = virtualResolution;
                info.scissorMaxY = virtualResolution;
                info.viewportScaleX = 1.0f;
                info.viewportScaleY = 1.0f;
            }
            continue;
        }
        if (!view.visibility) continue;
        info.scissorMaxX = view.visibility->GetWidth();
        info.scissorMaxY = view.visibility->GetHeight();
        info.viewportScaleX = 1.0f;
        info.viewportScaleY = 1.0f;
    }
    return rows;
}

bool CLodDeclaredViewRasterTable::Update(std::span<const clod::CLodViewInput> views, uint32_t viewCount,
    CLodRasterOutputKind outputKind, bool bindVisibility) {
    auto rows = BuildCLodVisibilityViewRasterInfoRows(views, viewCount, outputKind);
    // The row count is part of the declaration. It grows in powers of two, so new views (shadow cascades, say)
    // only rarely make the pass declare again.
    rows.resize((std::max<size_t>)(16u, std::bit_ceil(rows.size())));
    std::vector<Input> inputs;
    if (bindVisibility && outputKind != CLodRasterOutputKind::VirtualShadow)
        for (const auto& view : views)
            if (view.cameraBufferIndex < rows.size() && view.visibility)
                inputs.push_back({view.cameraBufferIndex, view.visibility});
    const bool changed = inputs != m_inputs || rows.size() != m_rows.size();
    m_inputs = std::move(inputs);
    m_rows = std::move(rows);
    m_bindVisibility = bindVisibility && outputKind != CLodRasterOutputKind::VirtualShadow;
    return changed;
}

void CLodDeclaredViewRasterTable::Declare(org::PassBuilder& builder) {
    m_declaration = {};
    m_declaration.layout = org::DeclaredTableLayout<CLodViewRasterInfo>(m_rows.size());
    m_declaration.rows = m_rows.size();
    m_declaration.routesVisibility = m_bindVisibility;
    for (const auto& input : m_inputs)
        builder.UnorderedAccess(input.visibility, org::UavView{},
            m_declaration.layout.Field(input.camera, &CLodViewRasterInfo::visibilityUAVDescriptorIndex));
    m_declaration.visibilityCameras = InputCameras();
}

std::vector<uint32_t> CLodDeclaredViewRasterTable::InputCameras() const {
    std::vector<uint32_t> cameras;
    for (const auto& input : m_inputs) cameras.push_back(input.camera);
    std::sort(cameras.begin(), cameras.end());
    return cameras;
}

uint32_t CLodDeclaredViewRasterTable::Publish(const org::PassPrepareContext& preparation,
    const org::PreparedTablePublisher& publisher, const CLodViewRasterDeclaration& declared) const {
    const auto cameras = InputCameras();
    return declared.Publish(preparation, publisher, m_rows, cameras);
}

bool CLodDeclaredViewRasterTable::Admits(const CLodViewRasterDeclaration& declared, uint32_t camera) const {
    const bool hasVisibility = std::any_of(m_inputs.begin(), m_inputs.end(),
        [&](const Input& input) { return input.camera == camera; });
    return declared.Admits(camera, hasVisibility);
}

bool CLodViewRasterDeclaration::Routes(uint32_t camera) const {
    return std::binary_search(visibilityCameras.begin(), visibilityCameras.end(), camera);
}

bool CLodViewRasterDeclaration::Admits(uint32_t camera, bool hasVisibility) const {
    return camera < rows && (!routesVisibility || !hasVisibility || Routes(camera));
}

uint32_t CLodViewRasterDeclaration::Publish(const org::PassPrepareContext& preparation,
    const org::PreparedTablePublisher& publisher, std::span<const CLodViewRasterInfo> live,
    std::span<const uint32_t> liveVisibilityCameras) const {
    std::vector<CLodViewRasterInfo> rows(live.begin(), live.begin() + (std::min)(live.size(), this->rows));
    rows.resize(this->rows);
    if (routesVisibility)
        for (const auto camera : liveVisibilityCameras)
            if (camera < rows.size() && !Routes(camera)) rows[camera] = {};
    return layout.Publish(preparation, publisher, std::span<const CLodViewRasterInfo>(rows));
}
