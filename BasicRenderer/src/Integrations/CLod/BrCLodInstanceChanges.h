#pragma once

#include <functional>
#include <memory>

#include <flecs.h>

#include "BasicRenderer/Extensions/VirtualGeometry/CLodInstances.h"
#include "BasicRenderer/Scene/RendererComponents.h"

// BasicRenderer's side of CLod's per-frame instance changes (CLodInstances.h): its entities tagged
// Components::RenderTransformUpdated, as virtual shadow invalidation read them before the contract. Those in their convergence
// frame (Components::RenderTransformNeedsConvergence, the frame after the change) are reported settled.
namespace br::render {

	class BrCLodInstanceChanges final : public clod::ICLodInstanceChanges {
	public:
		using Query = flecs::query<const Components::ObjectDrawInfo>;

		// Active entities whose render transform changed this frame and that are not kept out of the shadow pass. Builds on
		// the ECS world, so it needs the render thread.
		static std::shared_ptr<Query> MakeMovedShadowCasterQuery();

		// query is made once on the render thread (FrameBuildInputs::vsmTransformChangedQuery). Null makes one here, which
		// needs the render thread.
		explicit BrCLodInstanceChanges(std::shared_ptr<Query> query);

		void ForEachMovedShadowCaster(const std::function<void(const clod::CLodInstanceChange&)>& visit) const override;

	private:
		std::shared_ptr<Query> m_query;
	};

} // namespace br::render
