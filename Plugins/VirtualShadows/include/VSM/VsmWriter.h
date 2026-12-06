#pragma once

// The writer contract of the virtual shadow map library: what a geometry system (CLod, grass, hair, ...) implements to draw
// its casters into the VSM, and what the VSM gives it in return.
//
// A writer adds passes at two points of the VSM's frame:
// - preparation, after the VSM has freed the pages that scrolled out and before it turns invalidations into dirty pages
//   (vsm.prepare). A writer culls or animates here, and may enqueue invalidations;
// - raster, after the pages are allocated, cleared and their active blocks built (vsm.raster.begin) and before the VSM
//   finalizes fallback pages (vsm.raster.end). A writer draws its casters here, with VsmWriterWriteDepthAtVirtualTexel
//   (shader side: VsmShaders/vsmWriter.v1.hlsli).
// Writers run in registration order; the passes of one writer chain in the order it adds them.
//
// The shader side of the contract is vsm.writer.v1: the page table and physical page layout (vsm/vsmClipmap.hlsli), the
// depth encoding (vsm/vsmDepth.hlsli) and the write itself (vsm/vsmWriter.v1.hlsli).

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <VSM/VsmTypes.h>

#include "Render/RenderGraph/ModuleBindings.h"
#include "Render/RenderGraph/RenderGraphExtension.h"

namespace org { class Buffer; }
namespace org { class PixelBuffer; }

namespace vsm {

// Symbolic anchors: the points of the VSM's frame a writer orders its own passes against. A host binds them to the passes of
// the VSM it runs (Anchors below; ModuleBindings::anchors for a module extension).
inline constexpr std::string_view kAnchorPrepare = "vsm.prepare";          // pages that scrolled out are freed
inline constexpr std::string_view kAnchorRasterBegin = "vsm.raster.begin"; // pages allocated, cleared, active blocks built
inline constexpr std::string_view kAnchorRasterEnd = "vsm.raster.end";     // writers are done; fallback pages are finalized
inline constexpr std::string_view kAnchorFinalize = "vsm.finalize";        // the VSM is complete for receivers this frame

// The anchor the VSM orders its own frame against, which the host binds (ModuleBindings::anchors) to the pass its first pass
// follows: the frame's view data is current, and whatever streams geometry has begun its frame.
inline constexpr std::string_view kHostAnchorFrameBegin = "vsm.frame-begin";

// The host passes the anchors stand for.
struct Anchors {
    std::string prepare;
    std::string rasterBegin;
    std::string rasterEnd;
    std::string finalize;

    // The pass a symbolic anchor stands for, or the anchor itself when it is not one of the VSM's.
    std::string Resolve(std::string_view anchor) const;
    // Adds the four anchors to a module extension's bindings.
    void AddTo(org::ModuleBindings& bindings) const;
};

// The VSM's resources and services, as a writer's passes draw with them. Resources are those of the graph being built.
struct WriterContext {
    std::shared_ptr<org::PixelBuffer> pageTable;
    std::shared_ptr<org::PixelBuffer> staticPhysicalPages;
    std::shared_ptr<org::PixelBuffer> dynamicPhysicalPages;
    std::shared_ptr<org::Buffer> clipmapInfo;
    std::shared_ptr<org::Buffer> compactShadowCameras;
    std::shared_ptr<org::Buffer> staticActiveBlockMetadata;
    std::shared_ptr<org::Buffer> dynamicActiveBlockMetadata;
    std::shared_ptr<org::Buffer> directionalPageViews;
    std::shared_ptr<org::Buffer> statistics;
    std::shared_ptr<InvalidationQueue> invalidationQueue;
    std::shared_ptr<const State> state;
    Anchors anchors;
};

// What a writer gets when it joins a VSM: the queue it enqueues invalidations on, the state it reads, the anchors it may
// order its own (non-VSM) passes against.
struct Registration {
    std::shared_ptr<InvalidationQueue> invalidationQueue;
    std::shared_ptr<const State> state;
    Anchors anchors;
};

// Optional graph-resource metadata for writer-owned uint counter buffers. The host reads these after completionPassName while
// VSM telemetry is enabled.
struct TelemetryTag {
    std::string providerId;
    std::string completionPassName;
};

// Places a writer's passes: each after the previous one (the first after the point the builder starts from), and all before
// the point the builder ends at.
class PassBuilder {
public:
    PassBuilder(std::vector<org::ExternalPassDesc>& passes, std::string afterPass, std::string beforePass = {});

    void Add(org::ExternalPassDesc pass);
    // For a writer that orders its passes itself (CLod's culling and raster chain, whose passes depend on each other in more
    // than a line): the passes keep their own insert points, which must place them after LastPassName(); the builder's end
    // point is not added to them. lastPass, the writer's final pass, is where the next writer (or the VSM) continues from.
    void AddOrdered(std::vector<org::ExternalPassDesc> passes, std::string lastPass);
    const std::string& LastPassName() const;

private:
    std::vector<org::ExternalPassDesc>& m_passes;
    std::string m_lastPass;
    std::string m_beforePass;
};

class IWriter {
public:
    virtual ~IWriter() = default;
    // A stable, unique id, for example "SARP.Grass".
    virtual std::string_view Id() const noexcept = 0;
    // Writers with continuously deforming geometry can extend the dynamic region beyond the host's skeletal-animation radius.
    // Zero leaves the host's policy unchanged.
    virtual float RequestedDynamicRadius() const { return 0.0f; }
    virtual void OnRegistered(const Registration& registration) { (void)registration; }
    virtual void GatherPreparation(const WriterContext& context, PassBuilder& builder) = 0;
    virtual void GatherRaster(const WriterContext& context, PassBuilder& builder) = 0;
};

// The writers of one frame graph build, over the VSM's persistent queue and state. The writers are extension instances of that
// build's graph, so the registry must be used only by that graph (its passes and extensions), never after it.
class WriterRegistry {
public:
    // Without a queue or state the registry makes its own.
    explicit WriterRegistry(
        std::shared_ptr<InvalidationQueue> invalidationQueue = {},
        std::shared_ptr<const State> state = {},
        Anchors anchors = {});
    void Register(IWriter& writer);
    bool Empty() const noexcept { return m_writers.empty(); }
    size_t Size() const noexcept { return m_writers.size(); }
    float RequestedDynamicRadius() const;
    const std::shared_ptr<InvalidationQueue>& GetInvalidationQueue() const noexcept { return m_invalidationQueue; }
    const std::shared_ptr<const State>& GetState() const noexcept { return m_state; }
    const Anchors& GetAnchors() const noexcept { return m_anchors; }
    void GatherPreparation(const WriterContext& context, PassBuilder& builder) const;
    void GatherRaster(const WriterContext& context, PassBuilder& builder) const;

private:
    std::vector<IWriter*> m_writers;
    std::unordered_map<std::string, IWriter*> m_writerIds;
    std::shared_ptr<InvalidationQueue> m_invalidationQueue;
    std::shared_ptr<const State> m_state;
    Anchors m_anchors;
};

} // namespace vsm
