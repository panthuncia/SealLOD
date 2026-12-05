#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include "VirtualGeometry/GraphIntegration/CLodExtensionComponents.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodBuildContext.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodDiagnostics.h"
#include "VirtualGeometry/GraphIntegration/CLodDiagnosticsRegistry.h"
#include "BasicRenderer/Pipeline/RenderPhase.h"
#include "BuiltinRenderPasses.h"
#include "Resources/PixelBuffer.h"
#include "Resources/Resource.h"

struct CLodVariantTraits {
    enum class ScheduleMode : uint8_t {
        TwoPassVisibility,
        SinglePassCullOnly,
        SinglePassDeepVisibility
    };

    CLodExtensionType type;
    // The variant CLod's diagnostics directory lists the variant's published resources under.
    clod::CLodDiagnosticVariant diagnosticVariant;
    std::string_view passPrefix;
    std::string_view resourcePrefix;
    std::string_view renderPhaseName;
    CLodRasterOutputKind rasterOutputKind;
    ScheduleMode scheduleMode = ScheduleMode::TwoPassVisibility;
    bool ownsStreaming = false;
    bool usesPhase2OcclusionReplay = false;
    bool schedulesPerViewDepthCopy = false;
    bool schedulesStructuralPasses = false;
};

const CLodVariantTraits& GetVariantTraits(CLodExtensionType type);

// The diagnostics buffer names (clod::CLodDiagnosticBufferBit) a directory tag stands for: 0 for the tags no diagnostics lookup
// names (CLodDiagnostics.cpp made its ECS queries from the ones below).
template<typename Tag>
constexpr uint32_t CLodDiagnosticBufferBitsOf()
{
    using clod::CLodDiagnosticBuffer;
    using clod::CLodDiagnosticBufferBit;
    if constexpr (std::is_same_v<Tag, CLodWorkGraphTelemetryBufferTag>) return CLodDiagnosticBufferBit(CLodDiagnosticBuffer::WorkGraphTelemetry);
    else if constexpr (std::is_same_v<Tag, VisibleClustersBufferTag>) return CLodDiagnosticBufferBit(CLodDiagnosticBuffer::VisibleClusters);
    else if constexpr (std::is_same_v<Tag, VisibleClustersCounterTag>) return CLodDiagnosticBufferBit(CLodDiagnosticBuffer::VisibleClustersCounter);
    else if constexpr (std::is_same_v<Tag, CLodPrimaryPhase1RasterIndirectArgsTag>) return CLodDiagnosticBufferBit(CLodDiagnosticBuffer::Phase1RasterIndirectArgs);
    else if constexpr (std::is_same_v<Tag, CLodPrimaryPhase1RasterHistogramTag>) return CLodDiagnosticBufferBit(CLodDiagnosticBuffer::Phase1RasterHistogram);
    else if constexpr (std::is_same_v<Tag, CLodPrimaryPhase1SwRasterHistogramTag>) return CLodDiagnosticBufferBit(CLodDiagnosticBuffer::Phase1SwRasterHistogram);
    else if constexpr (std::is_same_v<Tag, CLodPrimaryPhase1SwRasterIndirectArgsTag>) return CLodDiagnosticBufferBit(CLodDiagnosticBuffer::Phase1SwRasterIndirectArgs);
    else if constexpr (std::is_same_v<Tag, CLodPrimaryPhase1SwVisibleClustersCounterTag>) return CLodDiagnosticBufferBit(CLodDiagnosticBuffer::Phase1SwVisibleClustersCounter);
    else if constexpr (std::is_same_v<Tag, CLodOcclusionReplayStateBufferTag>) return CLodDiagnosticBufferBit(CLodDiagnosticBuffer::OcclusionReplayState);
    else if constexpr (std::is_same_v<Tag, CLodReyesTelemetryBufferPhase1Tag>) return CLodDiagnosticBufferBit(CLodDiagnosticBuffer::ReyesTelemetryPhase1);
    else if constexpr (std::is_same_v<Tag, CLodReyesTelemetryBufferPhase2Tag>) return CLodDiagnosticBufferBit(CLodDiagnosticBuffer::ReyesTelemetryPhase2);
    else if constexpr (std::is_same_v<Tag, CLodDeepVisibilityCounterTag>) return CLodDiagnosticBufferBit(CLodDiagnosticBuffer::DeepVisibilityCounter);
    else if constexpr (std::is_same_v<Tag, CLodDeepVisibilityOverflowCounterTag>) return CLodDiagnosticBufferBit(CLodDiagnosticBuffer::DeepVisibilityOverflowCounter);
    else if constexpr (std::is_same_v<Tag, CLodDeepVisibilityStatsTag>) return CLodDiagnosticBufferBit(CLodDiagnosticBuffer::DeepVisibilityStats);
    else if constexpr (std::is_same_v<Tag, CLodVirtualShadowStatsTag>) return CLodDiagnosticBufferBit(CLodDiagnosticBuffer::VirtualShadowStats);
    else if constexpr (std::is_same_v<Tag, CLodVirtualShadowRuntimeStateTag>) return CLodDiagnosticBufferBit(CLodDiagnosticBuffer::VirtualShadowRuntimeState);
    else return 0u;
}

// Publishes a CLod resource in CLod's diagnostics directory (CLodDiagnosticsRegistry), under the variant and the buffer names of
// Tags, keyed by its name. `visibleClusterCapacity` is the capacity FindCLodVisibleClusterCapacity reports. Inside a build
// (`context` in its build) this is recorded and made when the host publishes the build; a resource published earlier under the
// same name leaves the directory then. Without a context or outside its build, it is made now.
template<typename... Tags>
void PublishCLodResource(clod::CLodBuildContext* context, const CLodVariantTraits& traits, const std::shared_ptr<org::Resource>& resource,
    std::optional<uint32_t> visibleClusterCapacity = std::nullopt)
{
    if (!resource) {
        return;
    }
    clod::CLodDiagnosticRecord record;
    record.kind = clod::CLodDiagnosticRecord::Kind::Publish;
    record.resource = resource;
    record.variant = traits.diagnosticVariant;
    record.buffers = (0u | ... | CLodDiagnosticBufferBitsOf<Tags>());
    record.visibleClusterCapacity = visibleClusterCapacity;
    record.key = resource->GetName();
    clod::RecordCLodDiagnostic(context, std::move(record));
}

// Takes a CLod resource out of the diagnostics directory's lookups (recorded like PublishCLodResource).
inline void UnpublishCLodResource(clod::CLodBuildContext* context, const std::shared_ptr<org::Resource>& resource)
{
    if (!resource) {
        return;
    }
    clod::CLodDiagnosticRecord record;
    record.kind = clod::CLodDiagnosticRecord::Kind::Unpublish;
    record.resource = resource;
    clod::RecordCLodDiagnostic(context, std::move(record));
}

std::string MakeVariantPassName(const CLodVariantTraits& traits, std::string_view suffix);
std::string MakeVariantResourceName(const CLodVariantTraits& traits, std::string_view suffix);
std::string GetVariantTechniquePath(const CLodVariantTraits& traits, std::string_view passName);

org::TextureDescription CreateVirtualShadowPageTableDescription();
org::TextureDescription CreateVirtualShadowPhysicalPagesDescription(uint32_t backingResolution, uint32_t maxPhysicalPages);
org::TextureDescription CreateVirtualShadowDirtyHierarchyDescription();

// The primary view's visibility buffer, which CLod's opaque raster writes: 64-bit keys (CLodVisKeySpace.h) in two 32-bit
// channels. It is a transient of the graphs that use it (allowAlias): one object for all of them, placed by each graph's
// alias plan. The renderer keeps it in its frame interface and makes it again for another size.
org::TextureDescription CreateCLodVisibilityBufferDescription(uint32_t width, uint32_t height);
std::shared_ptr<org::PixelBuffer> CreateCLodVisibilityBuffer(uint32_t width, uint32_t height);