#include "Integrations/CLod/BrCLodPublishedState.h"

#include <cstdint>
#include <memory>
#include <utility>

#include <ORGClusterLOD/Runtime/CLodPhase.h>

#include <BasicRenderer/Extensions/Resources/PublishedStateResourceResolver.h>
#include <BasicRenderer/Extensions/VirtualGeometry/CLodFrame.h>
#include <BasicRenderer/Pipeline/RenderPhase.h>
#include <BasicRenderer/Streaming/PublishedRendererState.h>
#include <BasicRenderer/Streaming/RendererStateArtifacts.h>
#include "Integrations/CLod/BrCLodSceneInputs.h"
#include "Integrations/CLod/Publication/CLodResidencyStorageArtifacts.h"
#include "Render/PassBuilders.h"
#include "Resources/Buffers/Buffer.h"

namespace br::render {

	namespace {

		class BrCLodNonResidentBitsBinding final : public org::clod::ICLodNonResidentBitsBinding {
		public:
			explicit BrCLodNonResidentBitsBinding(std::shared_ptr<org::Buffer> fallback)
				: m_resolver(std::make_shared<PublishedStateResourceResolver>(
					PublishedStateSource::ProcessSource(),
					PublishedResourceKey{ PublishedFragmentKind::Geometry, PublishedResourceUsage::ShaderResource, 0, 0,
						kCLodNonResidentBitsCatalogVariant },
					std::move(fallback))) {}

			std::shared_ptr<org::IResourceResolver> Resolver() const override { return m_resolver; }

			std::shared_ptr<org::Buffer> FrameBits(const org::clod::CLodFrame& frame) const override {
				// The frame's host publication is a PublishedRendererState (BrCLodFrameSource).
				const auto published = std::static_pointer_cast<const PublishedRendererState>(frame.hostPublication);
				const auto resources = m_resolver->ResolveFrom(published);
				return resources.empty() ? nullptr : std::dynamic_pointer_cast<org::Buffer>(resources.front());
			}

		private:
			std::shared_ptr<PublishedStateResourceResolver> m_resolver;
		};

		class BrCLodPublishedState final : public org::clod::ICLodPublishedState {
		public:
			std::shared_ptr<org::clod::ICLodNonResidentBitsBinding> BindNonResidentBits(std::shared_ptr<org::Buffer> fallback) const override {
				return std::make_shared<BrCLodNonResidentBitsBinding>(std::move(fallback));
			}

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
