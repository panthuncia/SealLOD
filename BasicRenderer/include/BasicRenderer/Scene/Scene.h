#pragma once

#include <unordered_map>
#include <string>
#include <memory>
#include <ctime>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <flecs.h>
#include <atomic>
#include "BasicScene/EcsEntityPool.h"
#include "BasicRenderer/Scene/Animation/Skeleton.h"
#include <BasicRenderer/Assets/MeshData.h>
#include <BasicRenderer/Extensions/SettingAccess.h>
#include "BasicRenderer/Scene/SceneIngestionServices.h"
#include "BasicRenderer/Pipeline/RasterBucketFlags.h"

namespace org { class DynamicGloballyIndexedResource; }
namespace br::import { struct ImportedAssetPayload; }
class Material;
class MeshInstance;

class Scene {
public:
    Scene();
    ~Scene();
    flecs::entity CreateDirectionalLightECS(std::wstring name, DirectX::XMFLOAT3 color, float intensity, DirectX::XMFLOAT3 direction, bool shadowCasting = true);
    // Point and spot lights fall off as inverse square, bounded below by sourceRadius and windowed to zero at range
    // (lightModel.hlsli). A range of zero or less picks the distance where intensity / d^2 falls to 0.3.
    // Cone angles are half-angles in radians.
    flecs::entity CreatePointLightECS(std::wstring name, DirectX::XMFLOAT3 position, DirectX::XMFLOAT3 color, float intensity, float range = 0.0f, float sourceRadius = 0.0f, bool shadowCasting = true);
    flecs::entity CreateSpotLightECS(std::wstring name, DirectX::XMFLOAT3 position, DirectX::XMFLOAT3 color, float intensity, DirectX::XMFLOAT3 direction, float innerConeAngle, float outerConeAngle, float range = 0.0f, float sourceRadius = 0.0f, bool shadowCasting = true);
    flecs::entity CreateRenderableEntityECS(const std::vector<std::shared_ptr<Mesh>>& meshes, std::wstring name);
    flecs::entity CreateRenderableEntityECS(
        const std::vector<std::shared_ptr<Mesh>>& meshes,
        std::wstring name,
        std::optional<std::uint64_t> stableSceneID,
        DirectX::XMMATRIX initialMatrix,
        bool assignNames = true);
    flecs::entity CreateInstancedRenderableEntityECS(
        const std::vector<std::shared_ptr<Mesh>>& meshes,
        std::wstring name,
        std::optional<std::uint64_t> stableSceneID,
        const std::vector<DirectX::XMMATRIX>& instanceMatrices,
        bool assignNames = true);
    // A loaded model as movable entities: a root carrying the model's transform (world, its initial local transform
    // under the scene root), with one renderable child per part at the part's own placement. Moving the root moves the
    // whole model. Parts without meshes are skipped; skinned parts are skinned entities.
    flecs::entity InstantiateModel(const br::import::ImportedAssetPayload& payload, std::wstring name, DirectX::XMMATRIX world);
    // Releases a model InstantiateModel created: its renderables go back to the pool, then the root is destroyed.
    void ReleaseModel(flecs::entity root);
    void ReserveRenderableEntityPool(std::size_t count);
    void ReleaseRenderableEntityECS(flecs::entity entity);
    void BeginRenderableActivationBatch();
    void EndRenderableActivationBatch();
    struct RenderableEntityPoolStats {
        br::ecs::EcsEntityPoolStats pool;
        std::uint64_t entityAcquireUs = 0;
        std::uint64_t entitySetupUs = 0;
        std::uint64_t entityActivateUs = 0;
        std::uint64_t activationSkinUs = 0;
        std::uint64_t activationMaterialUs = 0;
        std::uint64_t activationGlobalMeshUs = 0;
        std::uint64_t activationMeshInstanceUs = 0;
        std::uint64_t activationWorkloadUs = 0;
        std::uint64_t activationIndirectFlushUs = 0;
        std::uint64_t meshInstanceCreateUs = 0;
        std::uint64_t entityReleaseUs = 0;
    };
    RenderableEntityPoolStats GetRenderableEntityPoolStats() const;
    flecs::entity GetRoot() const;
    uint64_t GetSceneID() const;
    // Makes the primary camera. A second call replaces it: the entity GetPrimaryCamera returned before is destroyed.
    void SetCamera(XMFLOAT3 pos, XMFLOAT3 lookAt, DirectX::XMFLOAT3 up, float fov, float aspect, float zNear, float zFar);
    // Changes the primary camera's lens in place, keeping its view and its renderer state.
    void SetCameraProjection(float fov, float aspect, float zNear, float zFar);
    // The primary camera's next frame shares nothing with the one before (a cut): temporal passes start their history over. It
    // travels with the camera's pose, so call it when setting the new one. Steps longer than br::render::kCameraCutDistance
    // are taken as cuts without it; a changed field of view is never one.
    void RequestHistoryReset();
    flecs::entity& GetPrimaryCamera();
    bool HasUsablePrimaryCamera() const;
    Components::Position& GetPrimaryCameraPosition();
    Components::Rotation& GetPrimaryCameraRotation();
    void PropagateTransforms();
    void Activate(br::render::SceneIngestionServices services);
    void Deactivate();
    bool SetMeshInstanceMaterialOverride(flecs::entity entity, std::size_t meshInstanceIndex, std::shared_ptr<Material> material);
    void DisableShadows();

private:
    static std::atomic<uint64_t> globalSceneCount;
    uint64_t m_sceneID = 0;
    flecs::entity m_primaryCamera;

    unsigned int numObjects = 0;

    flecs::entity ECSSceneRoot;
    br::ecs::EcsEntityPool m_renderableEntityPool;
    bool m_renderableActivationBatchActive = false;
    std::unordered_set<DrawWorkloadKey, DrawWorkloadKey::Hasher> m_batchedActivationWorkloads;
    struct BatchedMaterialUsage {
        Material* material = nullptr;
        unsigned int slot = 0;
        unsigned int deferredCount = 0;
    };
    struct BatchedRasterBucketUsage {
        MaterialRasterFlags flags = MaterialRasterFlagsNone;
        unsigned int slot = 0;
        unsigned int deferredCount = 0;
    };
    std::unordered_map<uint32_t, BatchedMaterialUsage> m_batchedMaterialUsages;
    std::unordered_map<uint32_t, BatchedRasterBucketUsage> m_batchedRasterBucketUsages;
    std::uint64_t m_renderableEntityAcquireUs = 0;
    std::uint64_t m_renderableEntitySetupUs = 0;
    std::uint64_t m_renderableEntityActivateUs = 0;
    std::uint64_t m_renderableActivationSkinUs = 0;
    std::uint64_t m_renderableActivationMaterialUs = 0;
    std::uint64_t m_renderableActivationGlobalMeshUs = 0;
    std::uint64_t m_renderableActivationMeshInstanceUs = 0;
    std::uint64_t m_renderableActivationWorkloadUs = 0;
    std::uint64_t m_renderableActivationIndirectFlushUs = 0;
    std::uint64_t m_renderableMeshInstanceCreateUs = 0;
    std::uint64_t m_renderableEntityReleaseUs = 0;

    br::render::SceneIngestionServices m_sceneIngestionServices;

    std::function<void(std::vector<float>)> setDirectionalLightCascadeSplits;
    std::function<uint8_t()> getNumDirectionalLightCascades;
    std::function<float()> getMaxShadowDistance;

    br::extensions::SettingSubscription m_renderResSubscription;

    void MakeResident();
    void MakeNonResident();
    flecs::entity CreateLightECS(std::wstring name, Components::LightType type, DirectX::XMFLOAT3 position, DirectX::XMFLOAT3 color, float intensity, float range, float sourceRadius, DirectX::XMFLOAT3 direction, float innerConeAngle, float outerConeAngle, bool shadowCasting);
    void ActivateRenderable(flecs::entity& entity);
    // What an active instance holds besides its mesh and its template row: the material use (br::render::MeshMaterialUse), and
    // in it the draws CountDraws counted. Both are given back when the instance drops the use (MeshInstance::ReleaseResidency).
    void AcquireMaterialUse(MeshInstance& meshInstance, const std::shared_ptr<Material>& material);
    void CountDraws(MeshInstance& meshInstance);
    void ActivateLight(flecs::entity& entity);
    void ActivateCamera(flecs::entity& entity);

    // Cached queries for PropagateTransforms (must be destroyed before the world)
    flecs::query<> m_updatedCleanupQuery;
    flecs::query<> m_dirtyQuery;
    bool m_propagateQueriesBuilt = false;

    bool IsActive() const;
};
