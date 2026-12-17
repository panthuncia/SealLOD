#include "Integrations/CLod/BrCLodInstanceChanges.h"

#include <span>
#include <utility>

#include "Scene/ECS/RendererECSManager.h"

namespace br::render {

	std::shared_ptr<BrCLodInstanceChanges::Query> BrCLodInstanceChanges::MakeMovedShadowCasterQuery() {
		return std::make_shared<Query>(
			RendererECSManager::GetInstance().GetWorld().query_builder<const Components::ObjectDrawInfo>()
				.with<Components::Active>()
				.with<Components::RenderTransformUpdated>()
				.without<Components::SkipShadowPass>()
				.build());
	}

	BrCLodInstanceChanges::BrCLodInstanceChanges(std::shared_ptr<Query> query)
		: m_query(query ? std::move(query) : MakeMovedShadowCasterQuery()) {}

	void BrCLodInstanceChanges::ForEachMovedShadowCaster(const std::function<void(const clod::CLodInstanceChange&)>& visit) const {
		if (!m_query) return;
		// The query already leaves out entities with SkipShadowPass, so every change it yields casts shadows.
		m_query->each([&](flecs::entity entity, const Components::ObjectDrawInfo& drawInfo) {
			clod::CLodInstanceChange change;
			change.instances = std::span<const clod::CLodInstanceHandle>(drawInfo.instanceDrawRecordIndices);
			change.flags = clod::CLodInstanceShadowCaster | (entity.has<Components::Skinned>() ? clod::CLodInstanceSkinned : 0u);
			// The convergence frame (RendererFrameUpdate's cleanup of RenderTransformUpdated): the transform did not change
			// this frame, it changed last frame. CLod rerenders the caster's static shadow pages with it (D116).
			if (entity.has<Components::RenderTransformNeedsConvergence>()) change.flags |= clod::CLodInstanceSettled;
			visit(change);
		});
	}

} // namespace br::render
