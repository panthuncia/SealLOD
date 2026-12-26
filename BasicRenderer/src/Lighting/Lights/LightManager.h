#pragma once

#include <unordered_map>
#include <vector>
#include <algorithm>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <atomic>
#include <cstddef>
#include <array>
#include <map>
#include <set>
#include <string>

#include "BasicRenderer/Extensions/ShaderBuffers.h"
#include "Resources/ResourceIdentifier.h"
#include "Resources/Resource.h"
#include "Resources/ResourceGroup.h"
#include "Resources/Buffers/Buffer.h"
#include "Interfaces/IResourceResolver.h"
#include "Interfaces/IResourceProvider.h"
#include "BasicRenderer/Extensions/Buffers/LazyDynamicStructuredBuffer.h"
#include <BasicRenderer/Extensions/Resources/DynamicStructuredBuffer.h>
#include "BasicRenderer/Scene/Components.h"
#include "BasicRenderer/Scene/RendererComponents.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h"
#include "BasicRenderer/Streaming/LightStateArtifacts.h"
#include <ORGVirtualShadowMaps/VsmLightDirection.h>

namespace br::render { class IShadowViewService; }
namespace org { class RenderGraph; }
class SortedUnsignedIntBuffer;

// The sun as shaders see it (PerFrameCB::sunLightIndex/sunLightSlot): the first shadow-casting directional light, else
// the first directional one, by light buffer index. Both are 0xFFFFFFFF without one.
struct SunLightSelection {
	uint32_t lightIndex = 0xFFFFFFFFu;
	uint32_t activeSlot = 0xFFFFFFFFu;
};

// A light with a virtual shadow map, for the VSM debug views' light choice.
struct VirtualShadowDebugLight {
	uint32_t lightIndex = 0xFFFFFFFFu;
	std::string label;
};

// What the light grid last reported through Builtin::Light::CullingStats (LightManager::PollCullingStats).
struct LightCullingStats {
	uint32_t droppedLights = 0;      // (froxel, light) pairs the index buffer had no room for
	uint32_t overflowedClusters = 0; // froxels that dropped at least one light
	uint32_t storedLights = 0;       // (froxel, light) pairs stored
	uint32_t neededLights = 0;       // index entries the frame needed (may exceed the buffer's capacity)
	uint32_t maxNeededLights = 0;    // the most needed in any readback so far
	uint64_t readbacks = 0;          // readbacks so far; 0 until the first lands
};

struct AddLightReturn {
	Components::LightViewInfo lightViewInfo;
	std::optional<Components::FrustumPlanes> frustumPlanes;
};

class LightManager: public org::IResourceProvider {
public:
    std::vector<std::shared_ptr<const std::vector<std::byte>>> CaptureTableImages() const;
	static std::unique_ptr<LightManager> CreateUnique() {
		return std::unique_ptr<LightManager>(new LightManager());
	}
    ~LightManager();
    // Puts a light where its entity's world matrix is: position, direction (the matrix's +Z) and culling bounds.
    static void PlaceLight(LightInfo& light, const DirectX::XMMATRIX& world);
    AddLightReturn AddLight(LightInfo* lightInfo, uint64_t entityId);
    void RemoveLight(LightInfo* light);
	void RemoveLight(flecs::entity light);
	unsigned int GetNumLights();
	uint32_t GetNumDirectionalLights();
	SunLightSelection GetSunLight();
	// The counts and the sun that go with CaptureTableImages.
	br::render::FrameLights GetFrameLights();
	// Changes with the tables and shadow assignments, so an unchanged revision is an unchanged publication.
	uint64_t GetPublicationRevision() const noexcept { return m_publicationRevision.load(std::memory_order_acquire); }
    void SetCurrentCamera(flecs::entity camera);
	void SetShadowViewService(br::render::IShadowViewService* service);
	// Uploads a light's data if its row changes, stamping its slot's generation over data.generation: called every frame for
	// every light.
	void UpdateLightBufferView(org::BufferView* view, const LightInfo& data);
    void UpdateLightViewInfo(flecs::entity light);
	// The direction a directional light's shadow map is rendered from: held while the light turns less than
	// VsmDirectionalLightStepDegreesSettingName from it (ORGVirtualShadowMaps/VsmLightDirection.h). Shading and rays use the light's own.
	DirectX::XMFLOAT3 GetShadowDirection(uint32_t lightBufferIndex, const LightInfo& light);
	// The attached frame graph's build. A new one has an empty page cache, so held directions start over. Once a frame,
	// before UpdateLightViewInfo.
	void NoteFrameGraph(uint64_t buildSerial);
	// Chooses which shadow-casting spot and point lights have virtual shadow map faces (LocalShadowSelection.h),
	// creating and destroying their face views. Call once a frame, before the light tables are captured.
	// Without local shadow maps (stochastic lighting), every light's faces are released.
	void UpdateLocalShadows(bool localShadowMaps = true);
	std::vector<br::render::PublishedLocalShadowLight> CaptureLocalShadows();
	// The sun, if it has a virtual shadow map, then each spot and point light with faces, by light buffer index.
	std::vector<VirtualShadowDebugLight> GetVirtualShadowDebugLights();
	// Reads back Builtin::Light::CullingStats every few frames while LightCullingPass runs, logs it every 300 frames and
	// warns the first time a light is dropped. Call once a frame on the render thread; nothing waits for the readback.
	void PollCullingStats(org::RenderGraph* graph);
	LightCullingStats GetCullingStats() const;
	std::shared_ptr<org::Resource> ProvideResource(org::ResourceIdentifier const& key) override;
	std::vector<org::ResourceIdentifier> GetSupportedKeys() override;
	std::vector<org::ResourceIdentifier> GetSupportedResolverKeys() override;
	std::shared_ptr<org::IResourceResolver> ProvideResolver(org::ResourceIdentifier const& key) override;

private:
    LightManager();
	std::unordered_map<org::ResourceIdentifier, std::shared_ptr<org::Resource>, org::ResourceIdentifier::Hasher> m_resources;
	std::unordered_map<org::ResourceIdentifier, std::shared_ptr<org::IResourceResolver>, org::ResourceIdentifier::Hasher> m_resolvers;
	flecs::entity m_currentCamera;
    std::shared_ptr<org::LazyDynamicStructuredBuffer<LightInfo>> m_lightBuffer;
	std::shared_ptr<SortedUnsignedIntBuffer> m_activeLightIndices; // Sorted list of active light indices
    std::shared_ptr<DynamicStructuredBuffer<unsigned int>> m_directionalViewInfo; // Clipmap views' camera buffer indices.

	std::shared_ptr<org::ResourceGroup> m_pLightBufferResourceGroup;

	// Per light buffer slot: bumped each time the slot is given to a light (LightInfo::generation).
	std::vector<uint32_t> m_slotGenerations;
	// Per light buffer slot: the row last written, none after a write the buffer refused. Guarded by m_lightUpdateMutex.
	std::vector<std::optional<LightInfo>> m_writtenRows;
	// Mirrors of what the GPU tables hold, for choosing the sun: active light buffer indices, and the directional
	// lights among them with whether each casts shadows. Guarded by m_lightUpdateMutex.
	std::set<uint32_t> m_activeIndices;
	std::map<uint32_t, bool> m_directionalLights;
	// Each directional shadow caster's held shadow direction, by light buffer index. Guarded by m_lightUpdateMutex.
	std::map<uint32_t, org::vsm::ShadowDirectionHold> m_shadowDirections;
	uint64_t m_shadowDirectionGraph = 0;

	// The light grid's counters (LIGHT_CULLING_STATS_*), not aliased so they can be read after the graph.
	std::shared_ptr<org::Buffer> m_pCullingStatsBuffer;
	struct CullingStatsShared;
	std::shared_ptr<CullingStatsShared> m_cullingStats;
	uint64_t m_cullingStatsFrame = 0;

    // Settings funcs
	std::function<uint8_t()> getNumDirectionalLightCascades;
    std::function<uint16_t()> getShadowResolution;
	std::function<float()> getMaxShadowDistance;
	std::function<float()> getDirectionalShadowSceneExtent;
	std::function<float()> getDirectionalVirtualShadowSourceAngleDegrees;
	std::function<float()> getDirectionalVirtualShadowLightStepDegrees;
	std::function<uint32_t()> getLocalShadowMaxFaces;
	br::render::IShadowViewService* m_shadowViews = nullptr;
	// Spot and point lights with virtual shadow map faces, by light buffer index, and which faces are taken. Guarded
	// by m_lightUpdateMutex: UpdateLightBufferView stamps each light's first slice from them.
	struct LocalShadowAssignment {
		uint64_t entityId = 0;
		uint32_t firstFace = 0;
		uint32_t faceCount = 0;
		std::vector<uint64_t> viewIDs;
	};
	std::map<uint32_t, LocalShadowAssignment> m_localShadows;
	std::array<bool, org::vsm::VsmMaxLocalFaceCount> m_localFaceUsed{};

	std::mutex m_lightUpdateMutex;
	std::atomic_uint64_t m_publicationRevision{1};

	std::pair<Components::LightViewInfo, std::optional<Components::FrustumPlanes>>
		CreateDirectionalLightViewInfo(const LightInfo& info, uint32_t lightBufferIndex, uint64_t entityId);
	DirectX::XMVECTOR HoldShadowDirection(uint32_t lightBufferIndex, const LightInfo& light);
	// Writes a slot's row unless it holds these bytes; whether it wrote. m_lightUpdateMutex is held.
	bool WriteLightRow(uint32_t lightIndex, const LightInfo& row);
	void RebuildDirectionalLightViewInfoBuffer(std::optional<uint64_t> excludedLightEntityId = std::nullopt);

	void RemoveLightViewInfo(flecs::entity light);
	// Drops a light's faces: destroys their views and frees the faces. The caller re-uploads the light.
	void ReleaseLocalShadow(uint32_t lightIndex);
	void UpdateLocalShadowFaceViews(const LocalShadowAssignment& assignment, const LightInfo& light);
};
