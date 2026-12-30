#include "Integrations/CLod/BrCLodInstanceChanges.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <span>
#include <utility>

#include "BasicRenderer/Assets/Material.h"
#include "BasicRenderer/Assets/Geometry/MeshInstance.h"
#include "Scene/ECS/RendererECSManager.h"
#include "Scene/Objects/StaticShadowBounds.h"

namespace br::render {

	namespace {
		uint32_t CasterFlags(flecs::entity entity) {
			return org::clod::CLodInstanceShadowCaster | (entity.has<Components::Skinned>() ? org::clod::CLodInstanceSkinned : 0u);
		}

		void Visit(flecs::entity entity, const Components::ObjectDrawInfo& drawInfo, uint32_t flags, float boundsPadding,
			const std::function<void(const org::clod::CLodInstanceChange&)>& visit) {
			org::clod::CLodInstanceChange change;
			change.instances = std::span<const org::clod::CLodInstanceHandle>(drawInfo.instanceDrawRecordIndices);
			change.flags = flags;
			change.boundsPadding = boundsPadding;
			visit(change);
		}

		// Calls visit with the ids of the materials that the entity's meshes draw with.
		template <class Visitor>
		void ForEachMaterial(const Components::MeshInstances& meshes, Visitor&& visit) {
			for (const auto& instance : meshes.meshInstances) {
				if (!instance) continue;
				auto material = instance->GetEffectiveMaterial();
				if (!material && instance->GetMesh()) material = instance->GetMesh()->material;
				if (material) visit(static_cast<uint32_t>(material->GetMaterialID()));
				if (instance->HasMaterialOverride() || !instance->GetMesh()) continue;
				for (const auto& slotMaterial : instance->GetMesh()->GetMaterialPalette()) {
					if (slotMaterial != material) visit(static_cast<uint32_t>(slotMaterial->GetMaterialID()));
				}
			}
		}

		// An object-space sphere under a model matrix, as CLod's moved caster invalidation computes it (clodVsmWriter.hlsl).
		org::vsm::InvalidationBounds WorldBounds(const DirectX::XMFLOAT4& sphere, float padding, DirectX::FXMMATRIX model) {
			using namespace DirectX;
			XMFLOAT3 center{};
			XMStoreFloat3(&center, XMVector3Transform(XMVectorSet(sphere.x, sphere.y, sphere.z, 1.0f), model));
			const float scale = std::sqrt((std::max)({ XMVectorGetX(XMVector3LengthSq(model.r[0])),
				XMVectorGetX(XMVector3LengthSq(model.r[1])), XMVectorGetX(XMVector3LengthSq(model.r[2])) }));
			org::vsm::InvalidationBounds bounds;
			bounds.center = { center.x, center.y, center.z };
			bounds.radius = (std::max)(0.0f, sphere.w + padding) * scale;
			return bounds;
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

	BrCLodInstanceChanges::BrCLodInstanceChanges(std::shared_ptr<Query> query, WriteSequence writeSequence, std::shared_ptr<BrMaterialShapes> shapes,
		Departures departures)
		: m_query(query ? std::move(query) : MakeMovedShadowCasterQuery()), m_writeSequence(std::move(writeSequence)),
		m_departures(std::move(departures)), m_shapes(std::move(shapes)) {
		if (m_departures.invalidations && m_departures.drawSetSequence) ObserveDepartures();
	}

	BrCLodInstanceChanges::~BrCLodInstanceChanges() {
		for (const flecs::observer& observer : m_departureObservers) observer.destruct();
	}

	void BrCLodInstanceChanges::ObserveDepartures() {
		// Each fires while the entity still has the rest of what made it a caster, its meshes and its transform included.
		flecs::world& world = RendererECSManager::GetInstance().GetWorld();
		m_departureObservers.push_back(world.observer().with<Components::ObjectDrawInfo>().event(flecs::OnRemove).each([this](flecs::entity entity) {
			if (entity.has<Components::Active>() && !entity.has<Components::SkipShadowPass>()) NoteDeparted(entity);
		}));
		m_departureObservers.push_back(world.observer().with<Components::Active>().event(flecs::OnRemove).each([this](flecs::entity entity) {
			if (entity.has<Components::ObjectDrawInfo>() && !entity.has<Components::SkipShadowPass>()) NoteDeparted(entity);
		}));
		m_departureObservers.push_back(world.observer().with<Components::SkipShadowPass>().event(flecs::OnAdd).each([this](flecs::entity entity) {
			if (entity.has<Components::ObjectDrawInfo>() && entity.has<Components::Active>()) NoteDeparted(entity);
		}));
	}

	void BrCLodInstanceChanges::NoteDeparted(flecs::entity entity) {
		const auto* object = entity.try_get<Components::RenderableObject>();
		const auto* meshes = entity.try_get<Components::MeshInstances>();
		if (!object || !meshes) return;
		const auto* instances = entity.try_get<Components::InstanceTransforms>();
		std::scoped_lock lock(m_mutex);
		const float padding = BoundsPadding(entity);
		for (const auto& mesh : meshes->meshInstances) {
			if (!mesh) continue;
			const DirectX::XMFLOAT4 sphere = mesh->GetPerMeshInstanceBufferData().boundingSphere.sphere;
			if (instances && !instances->transforms.empty()) {
				for (const auto& transform : instances->transforms) m_departedNow.push_back(WorldBounds(sphere, padding, transform.matrix));
				continue;
			}
			// The previous transform too: the pages may still hold the object where its last move started.
			m_departedNow.push_back(WorldBounds(sphere, padding, object->perObjectCB.modelMatrix));
			if (std::memcmp(&object->perObjectCB.modelMatrix, &object->perObjectCB.prevModelMatrix, sizeof(DirectX::XMMATRIX)) != 0)
				m_departedNow.push_back(WorldBounds(sphere, padding, object->perObjectCB.prevModelMatrix));
		}
	}

	void BrCLodInstanceChanges::EnqueueDepartures(std::optional<std::uint64_t> publishedDrawSet) {
		if (!m_departedNow.empty()) {
			const std::uint64_t removed = m_departures.drawSetSequence();
			for (const auto& bounds : m_departedNow) m_departed.push_back({ bounds, removed });
			m_departedNow.clear();
		}
		// Past its capacity the queue invalidates every page, so the rest of a long list needs no entries.
		bool full = false;
		for (const Departed& departed : m_departed) {
			if (full) break;
			full = !m_departures.invalidations->Enqueue(departed.bounds);
		}
		std::erase_if(m_departed, [&](const Departed& departed) { return !publishedDrawSet || *publishedDrawSet >= departed.drawSetSequence; });
	}

	void BrCLodInstanceChanges::NoteStaticCasters(std::vector<DirectX::XMFLOAT4> spheres, std::uint64_t drawSetSequence,
		std::uint64_t listRevision) {
		if (spheres.empty() || !m_departures.invalidations) return;
		StaticChange change;
		change.load = listRevision != 0 && spheres.size() > kLoadSpheres;
		MergeShadowBounds(spheres, kMaxStaticSpheres);
		change.spheres = std::move(spheres);
		change.drawSetSequence = drawSetSequence;
		change.listRevision = listRevision;
		std::scoped_lock lock(m_staticMutex);
		if (m_staticChanges.size() < kMaxStaticChanges) {
			m_staticChanges.push_back(std::move(change));
			return;
		}
		StaticChange& last = m_staticChanges.back();
		last.spheres.insert(last.spheres.end(), change.spheres.begin(), change.spheres.end());
		MergeShadowBounds(last.spheres, kMaxStaticSpheres);
		last.drawSetSequence = (std::max)(last.drawSetSequence, change.drawSetSequence);
		last.listRevision = (std::max)(last.listRevision, change.listRevision);
		last.load = last.load || change.load;
	}

	void BrCLodInstanceChanges::EnqueueStaticChanges(std::optional<std::uint64_t> publishedDrawSet,
		const std::optional<PublishedLists>& publishedLists) {
		std::vector<DirectX::XMFLOAT4> spheres;
		{
			std::scoped_lock lock(m_staticMutex);
			if (m_staticChanges.empty()) return;
			const auto drawn = [&](const StaticChange& change) {
				return (!publishedDrawSet || *publishedDrawSet >= change.drawSetSequence) &&
					(change.listRevision == 0 || (publishedLists && publishedLists->revision >= change.listRevision));
			};
			bool loadDrawn = false, moreArrives = false;
			for (const StaticChange& change : m_staticChanges) {
				if (change.listRevision == 0) continue;
				if (!drawn(change)) moreArrives = true;
				else if (change.load) loadDrawn = true;
			}
			const bool hold = loadDrawn && moreArrives && m_loadHoldFrames < kMaxLoadHoldFrames;
			m_loadHoldFrames = hold ? m_loadHoldFrames + 1 : 0;
			std::vector<StaticChange> waiting;
			for (StaticChange& change : m_staticChanges) {
				if (drawn(change) && !(hold && change.load)) {
					spheres.insert(spheres.end(), change.spheres.begin(), change.spheres.end());
					if (change.listRevision == 0 || publishedLists->complete) continue;
					// Some of the arrivals may be past where culling stops: again with the next lists.
					change.listRevision = publishedLists->revision + 1;
				}
				waiting.push_back(std::move(change));
			}
			m_staticChanges = std::move(waiting);
		}
		MergeShadowBounds(spheres, kMaxStaticSpheres);
		for (const auto& sphere : spheres) {
			org::vsm::InvalidationBounds bounds;
			bounds.center = { sphere.x, sphere.y, sphere.z };
			bounds.radius = sphere.w;
			// Past its capacity the queue invalidates every page.
			if (!m_departures.invalidations->Enqueue(bounds)) break;
		}
	}

	float BrCLodInstanceChanges::BoundsPadding(flecs::entity entity) const {
		float padding = 0.0f;
		if (m_shapeState.displacing.empty()) return padding;
		if (const auto* meshes = entity.try_get<Components::MeshInstances>()) {
			ForEachMaterial(*meshes, [&](uint32_t material) {
				if (const auto found = m_shapeState.displacing.find(material); found != m_shapeState.displacing.end())
					padding = (std::max)(padding, found->second);
			});
		}
		return padding;
	}

	void BrCLodInstanceChanges::FindShapedObjects() {
		if (!m_objects) {
			m_objects = std::make_unique<ObjectQuery>(
				RendererECSManager::GetInstance().GetWorld().query_builder<const Components::ObjectDrawInfo, const Components::MeshInstances>()
					.with<Components::Active>()
					.without<Components::SkipShadowPass>()
					.detect_changes()
					.build());
			m_trackedGrew = true;
		}
		if (!m_objects->changed() && !m_trackedGrew) return;
		m_trackedGrew = false;
		m_materialObjects.clear();
		m_objectsById.clear();
		m_objects->each([&](flecs::entity entity, const Components::ObjectDrawInfo&, const Components::MeshInstances& meshes) {
			ForEachMaterial(meshes, [&](uint32_t material) {
				if (!m_trackedMaterials.contains(material)) return;
				auto& objects = m_materialObjects[material];
				if (objects.empty() || objects.back() != entity.id()) objects.push_back(entity.id());
			});
			if (m_trackedObjects.empty()) return;
			if (const auto* id = entity.try_get<Components::StableSceneID>(); id && m_trackedObjects.contains(id->value))
				m_objectsById[id->value] = entity.id();
		});
	}

	void BrCLodInstanceChanges::NoteShapes(const MaterialFrame& materials, std::unordered_map<flecs::entity_t, bool>& moved) {
		if (!m_shapes) return;
		std::unordered_set<flecs::entity_t> changedNow;
		const bool taken = m_shapes->Take(m_shapeState);
		if (taken) {
			for (const uint32_t material : m_shapeState.timed) m_trackedGrew |= m_trackedMaterials.insert(material).second;
			for (const auto& [material, root] : m_shapeState.changed) m_trackedGrew |= m_trackedMaterials.insert(material).second;
			for (const auto& [object, root] : m_shapeState.changedObjects) m_trackedGrew |= m_trackedObjects.insert(object).second;
		}
		const bool timed = materials.timeMoved && !m_shapeState.timed.empty();
		const bool changed = taken && (!m_shapeState.changed.empty() || !m_shapeState.changedObjects.empty());
		if (timed || changed) FindShapedObjects();
		if (changed) {
			const auto change = [&](flecs::entity_t object, uint64_t root) {
				auto& pending = m_pendingShapes[object];
				pending = (std::max)(pending, root);
				changedNow.insert(object);
			};
			for (const auto& [material, root] : m_shapeState.changed) {
				if (const auto objects = m_materialObjects.find(material); objects != m_materialObjects.end())
					for (const flecs::entity_t object : objects->second) change(object, root);
			}
			for (const auto& [id, root] : m_shapeState.changedObjects) {
				if (const auto object = m_objectsById.find(id); object != m_objectsById.end()) change(object->second, root);
			}
		}
		// Time: moved while it moves, settled in the first frame it does not.
		std::unordered_set<flecs::entity_t> timedNow;
		if (timed) {
			for (const uint32_t material : m_shapeState.timed) {
				if (const auto objects = m_materialObjects.find(material); objects != m_materialObjects.end())
					timedNow.insert(objects->second.begin(), objects->second.end());
			}
		}
		for (const flecs::entity_t object : m_timed) {
			if (!timedNow.contains(object)) moved.try_emplace(object, false);
		}
		for (const flecs::entity_t object : timedNow) moved[object] = true;
		m_timed = std::move(timedNow);
		// Values and edits: moved until the frame binds them, and in the frame they arrive, then settled.
		for (auto it = m_pendingShapes.begin(); it != m_pendingShapes.end();) {
			const bool seen = !materials.publishedRoot || *materials.publishedRoot >= it->second;
			if (seen && !changedNow.contains(it->first)) {
				moved.try_emplace(it->first, false);
				it = m_pendingShapes.erase(it);
				continue;
			}
			moved[it->first] = true;
			++it;
		}
	}

	void BrCLodInstanceChanges::BeginFrame(std::optional<std::uint64_t> publishedWriteSequence, const MaterialFrame& materials,
		std::optional<std::uint64_t> publishedDrawSet, std::optional<PublishedLists> publishedLists) {
		if (m_departures.invalidations) EnqueueStaticChanges(publishedDrawSet, publishedLists);
		if (!m_query || !m_writeSequence) return;
		std::scoped_lock lock(m_mutex);
		if (m_departures.invalidations) EnqueueDepartures(publishedDrawSet);
		const std::uint64_t written = m_writeSequence();
		// This frame's writes: a change (RenderTransformUpdated alone) or its convergence upload (with
		// RenderTransformNeedsConvergence, RendererFrameUpdate's cleanup), which is the write the object settles on.
		std::vector<flecs::entity_t> changed;
		m_query->each([&](flecs::entity entity, const Components::ObjectDrawInfo&) {
			m_pending[entity.id()] = written;
			if (!entity.has<Components::RenderTransformNeedsConvergence>()) changed.push_back(entity.id());
		});
		std::sort(changed.begin(), changed.end());

		std::unordered_map<flecs::entity_t, bool> moved; // every object to report: whether it moves (true) or settles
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
				moved.try_emplace(it->first, false);
				it = m_pending.erase(it);
				continue;
			}
			// Still moving as the GPU sees it: its pages under the published previous and current bounds go, and it draws
			// into the dynamic layer.
			moved[it->first] = true;
			++it;
		}
		NoteShapes(materials, moved);
		m_reports.clear();
		for (const auto& [object, moves] : moved) {
			const flecs::entity entity(world, object);
			if (!entity.is_alive() || !entity.has<Components::ObjectDrawInfo>() || !entity.has<Components::Active>() ||
				entity.has<Components::SkipShadowPass>()) continue;
			m_reports.push_back({object, CasterFlags(entity) | (moves ? 0u : org::clod::CLodInstanceSettled), BoundsPadding(entity)});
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
				Visit(entity, drawInfo, CasterFlags(entity) | (settled ? org::clod::CLodInstanceSettled : 0u), 0.0f, visit);
			});
			return;
		}
		std::scoped_lock lock(m_mutex);
		flecs::world_t* world = RendererECSManager::GetInstance().GetWorld().c_ptr();
		for (const Report& report : m_reports) {
			const flecs::entity entity(world, report.entity);
			if (!entity.is_alive()) continue;
			if (const auto* drawInfo = entity.try_get<Components::ObjectDrawInfo>()) Visit(entity, *drawInfo, report.flags, report.boundsPadding, visit);
		}
	}

} // namespace br::render
