#include "Integrations/CLod/BrCLodPublishedState.h"

#include <cstdint>
#include <memory>

#include <ORGClusterLOD/Runtime/CLodPhase.h>

#include <BasicRenderer/Extensions/Resources/PublishedStateResourceResolver.h>
#include <BasicRenderer/Pipeline/RenderPhase.h>
#include <BasicRenderer/Streaming/PublishedRendererState.h>
#include <BasicRenderer/Streaming/RendererStateArtifacts.h>
#include "Integrations/CLod/BrCLodSceneInputs.h"
#include "Render/PassBuilders.h"

namespace br::render {

	namespace {

		class BrCLodPublishedState final : public org::clod::ICLodPublishedState {
		public:
			void DeclareCullingInputs(org::RenderPassBuilder& builder, const org::clod::CLodPhase& phase, bool clodOnly) const override {
				PublishedResourceQuery drawLists{};
				drawLists.owner = PublishedFragmentKind::ActiveDrawLists;
				drawLists.usage = PublishedResourceUsage::ActiveDrawList;
				drawLists.renderPhaseHash = BrRenderPhaseOf(phase).hash;
				constexpr std::uint64_t clodBit = 1ull << 63u;
				if (clodOnly) drawLists.requiredVariantMask = clodBit;
				else drawLists.forbiddenVariantMask = clodBit;

				PublishedResourceQuery visibilityGenerations{};
				visibilityGenerations.owner = PublishedFragmentKind::DrawRecords;
				visibilityGenerations.usage = PublishedResourceUsage::ShaderResource;
				visibilityGenerations.requiredVariantMask = kObjectVisibilityGenerationVariant;

				builder.ShaderResource(PublishedStateResourceResolver(PublishedStateSource::ProcessSource(), drawLists));
				builder.ShaderResource(PublishedStateResourceResolver(PublishedStateSource::ProcessSource(), visibilityGenerations));
			}
		};

	} // namespace

	std::shared_ptr<const org::clod::ICLodPublishedState> MakeBrCLodPublishedState() {
		return std::make_shared<const BrCLodPublishedState>();
	}

} // namespace br::render
