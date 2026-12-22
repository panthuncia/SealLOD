#include "Integrations/CLod/BrCLodInstanceChanges.h"

#include <algorithm>
#include <span>
#include <utility>

#include "Scene/ECS/RendererECSManager.h"

namespace br::render {

	namespace {
		uint32_t CasterFlags(flecs::entity entity) {
			return org::clod::CLodInstanceShadowCaster | (entity.has<Components::Skinned>() ? org::clod::CLodInstanceSkinned : 0u);
		}

		void Visit(flecs::entity entity, const Components::ObjectDrawInfo& drawInfo, uint32_t flags,
			const std::function<void(const org::clod::CLodInstanceChange&)>& visit) {
			org::clod::CLodInstanceChange change;
			change.instances = std::span<const org::clod::CLodInstanceHandle>(drawInfo.instanceDrawRecordIndices);
			change.flags = flags;
			visit(change);
		}
	}

	std::shared_ptr<BrCLodInstanceChanges::Query> BrCLodInstanceChanges::MakeMovedShadowCasterQuery() {
		return std::make_shared<Query>(
			RendererECSManager::GetInstance().GetWorld().query_builder<const Components::ObjectDrawInfo>()
				.with<Components::Active>()
				.with<Components::RenderTransformUpdated>()
				.without<Components::SkipShadowPass>()
				.build());
	}

	BrCLodInstanceChanges::BrCLodInstanceChanges(std::shared_ptr<Query> query, WriteSequence writeSequence)
		: m_query(query ? std::move(query) : MakeMovedShadowCasterQuery()), m_writeSequence(std::move(writeSequence)) {}

	void BrCLodInstanceChanges::BeginFrame(std::optional<std::uint64_t> publishedWriteSequence) {
		if (!m_query || !m_writeSequence) return;
		std::scoped_lock lock(m_mutex);
		const std::uint64_t written = m_writeSequence();
		// This frame's writes: a change (RenderTransformUpdated alone) or its convergence upload (with
		// RenderTransformNeedsConvergence, RendererFrameUpdate's cleanup), which is the write the object settles on.
		std::vector<flecs::entity_t> changed;
		m_query->each([&](flecs::entity entity, const Components::ObjectDrawInfo&) {
			m_pending[entity.id()] = written;
			if (!entity.has<Components::RenderTransformNeedsConvergence>()) changed.push_back(entity.id());
		});
		std::sort(changed.begin(), changed.end());

		m_reports.clear();
		flecs::world_t* world = RendererECSManager::GetInstance().GetWorld().c_ptr();
		for (auto it = m_pending.begin(); it != m_pending.end();) {
			const flecs::entity entity(world, it->first);
			if (!entity.is_alive() || !entity.has<Components::ObjectDrawInfo>() || !entity.has<Components::Active>() ||
				entity.has<Components::SkipShadowPass>()) {
				it = m_pending.erase(it);
				continue;
			}
			const bool seen = !publishedWriteSequence || *publishedWriteSequence >= it->second;
			const bool changedNow = std::binary_search(changed.begin(), changed.end(), it->first);
			if (seen && !changedNow) {
				// The GPU's transform is the last one written and its previous transform is the same: rerender the caster's
				// static pages with it.
				m_reports.push_back({it->first, CasterFlags(entity) | org::clod::CLodInstanceSettled});
				it = m_pending.erase(it);
				continue;
			}
			// Still moving as the GPU sees it: its pages under the published previous and current bounds go, and it draws
			// into the dynamic layer.
			m_reports.push_back({it->first, CasterFlags(entity)});
			++it;
		}
		std::sort(m_reports.begin(), m_reports.end(), [](const Report& a, const Report& b) { return a.entity < b.entity; });
	}

	void BrCLodInstanceChanges::ForEachMovedShadowCaster(const std::function<void(const org::clod::CLodInstanceChange&)>& visit) const {
		if (!m_query) return;
		if (!m_writeSequence) {
			// The query already leaves out entities with SkipShadowPass, so every change it yields casts shadows.
			m_query->each([&](flecs::entity entity, const Components::ObjectDrawInfo& drawInfo) {
				// The convergence frame (RendererFrameUpdate's cleanup of RenderTransformUpdated): the transform did not change
				// this frame, it changed last frame. CLod rerenders the caster's static shadow pages with it.
				const bool settled = entity.has<Components::RenderTransformNeedsConvergence>();
				Visit(entity, drawInfo, CasterFlags(entity) | (settled ? org::clod::CLodInstanceSettled : 0u), visit);
			});
			return;
		}
		std::scoped_lock lock(m_mutex);
		flecs::world_t* world = RendererECSManager::GetInstance().GetWorld().c_ptr();
		for (const Report& report : m_reports) {
			const flecs::entity entity(world, report.entity);
			if (!entity.is_alive()) continue;
			if (const auto* drawInfo = entity.try_get<Components::ObjectDrawInfo>()) Visit(entity, *drawInfo, report.flags, visit);
		}
	}

} // namespace br::render
