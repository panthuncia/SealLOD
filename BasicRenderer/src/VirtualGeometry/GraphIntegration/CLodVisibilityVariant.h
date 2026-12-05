#pragma once

#include <memory>
#include <string>
#include <vector>

#include "Render/RenderGraph/RenderGraphExtension.h"
namespace org { class RenderGraph; }

class CLodRasterPipeline;
struct CLodVariantTraits;
namespace org { class ResourceGroup; }

// The visibility buffer variant's own passes in the CLod core extension: the raster of diced Reyes patches. It reads the core
// pipeline's buffers through CLodRasterPipeline::Resources().
class CLodVisibilityVariant {
public:
    static void AppendPhase1ReyesRasterPasses(
        const CLodRasterPipeline& pipeline,
        const CLodVariantTraits& traits,
        const std::shared_ptr<org::ResourceGroup>& slabGroup,
        std::vector<org::ExternalPassDesc>& outPasses);
    static void AppendPhase2ReyesRasterPasses(
        const CLodRasterPipeline& pipeline,
        const CLodVariantTraits& traits,
        const std::shared_ptr<org::ResourceGroup>& slabGroup,
        std::vector<org::ExternalPassDesc>& outPasses);
    static std::string AppendPhase1FineRasterPass(
        const CLodRasterPipeline& pipeline,
        const CLodVariantTraits& traits,
        const std::shared_ptr<org::ResourceGroup>& slabGroup,
        std::vector<org::ExternalPassDesc>& outPasses);
    static std::string AppendPhase2FineRasterPass(
        const CLodRasterPipeline& pipeline,
        const CLodVariantTraits& traits,
        const std::shared_ptr<org::ResourceGroup>& slabGroup,
        std::vector<org::ExternalPassDesc>& outPasses);

private:
    static void AppendReyesRasterPassesForPhase(
        const CLodRasterPipeline& pipeline,
        const CLodVariantTraits& traits,
        const std::shared_ptr<org::ResourceGroup>& slabGroup,
        std::vector<org::ExternalPassDesc>& outPasses,
        uint32_t phaseIndex);
    static std::string AppendFineRasterPassForPhase(
        const CLodRasterPipeline& pipeline,
        const CLodVariantTraits& traits,
        const std::shared_ptr<org::ResourceGroup>& slabGroup,
        std::vector<org::ExternalPassDesc>& outPasses,
        uint32_t phaseIndex);
};
