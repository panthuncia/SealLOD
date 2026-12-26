#pragma once

#include <DirectXMath.h>
#include <flecs.h>
#include <memory>
#include <unordered_map>
#include <vector>
#include <array>
#include <optional>
#include <string>
#include <unordered_set>

#include "BasicRenderer/Assets/TechniqueDescriptor.h"
#include "BasicRenderer/Extensions/ShaderBuffers.h"

class MeshInstance;
namespace org { class DynamicGloballyIndexedResource; }
class TextureAsset;
class Mesh;

namespace Components {
    struct Position {
        Position() : pos(DirectX::XMVectorZero()) {}
        Position(const DirectX::XMVECTOR& position) : pos(position) {}
        Position(double x, double y, double z) : pos(DirectX::XMVectorSet(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z), 0.0f)) {}
        Position(double x, double y, double z, double w) : pos(DirectX::XMVectorSet(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z), static_cast<float>(w))) {}
        Position(const DirectX::XMFLOAT3& position) : pos(DirectX::XMVectorSet(position.x, position.y, position.z, 0.0f)) {}
        DirectX::XMVECTOR pos;
    };
    struct Rotation {
        Rotation() : rot(DirectX::XMQuaternionIdentity()) {}
        Rotation(const DirectX::XMVECTOR& rotation) : rot(rotation) {}
        Rotation(double roll, double pitch, double yaw) : rot(DirectX::XMQuaternionRotationRollPitchYaw(static_cast<float>(roll), static_cast<float>(pitch), static_cast<float>(yaw))) {}
        Rotation(double x, double y, double z, double w) : rot(DirectX::XMVectorSet(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z), static_cast<float>(w))) {}
        Rotation(const DirectX::XMFLOAT4& rotation) : rot(DirectX::XMLoadFloat4(&rotation)) {}
        Rotation(const DirectX::XMFLOAT3& rotation) : rot(DirectX::XMQuaternionRotationRollPitchYaw(rotation.x, rotation.y, rotation.z)) {}
        DirectX::XMVECTOR rot;
    };
    struct Scale {
        Scale() : scale(DirectX::XMVectorSet(1.0f, 1.0f, 1.0f, 0.0f)) {}
        Scale(DirectX::XMVECTOR scale) : scale(scale) {}
        Scale(double x, double y, double z) : scale(DirectX::XMVectorSet(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z), 0.0f)) {}
        Scale(DirectX::XMFLOAT3 scale) : scale(DirectX::XMVectorSet(scale.x, scale.y, scale.z, 0.0f)) {}
        DirectX::XMVECTOR scale;
    };
    struct Transform {
        Transform() : pos(DirectX::XMVectorZero()), rot(DirectX::XMQuaternionIdentity()), scale(DirectX::XMVectorSet(1.0f, 1.0f, 1.0f, 0.0f)) {}
        Transform(const Position& position, const Rotation& rotation, const Scale& scale)
            : pos(position.pos), rot(rotation.rot), scale(scale.scale) {
        }
        Position pos;
        Rotation rot;
        Scale scale;
    };
    struct Matrix {
        Matrix() : matrix(DirectX::XMMatrixIdentity()) {}
        Matrix(const DirectX::XMMATRIX& matrix) : matrix(matrix) {}
        Matrix(const DirectX::XMFLOAT4X4& matrix) : matrix(DirectX::XMLoadFloat4x4(&matrix)) {}
        DirectX::XMMATRIX matrix;
    };

    struct ActiveScene {};
    struct GameScene { flecs::entity pipeline; };
    struct SceneRoot {};
    struct StableSceneID {
        uint64_t value = 0;
    };

    enum LightType {
        Point = 0,
        Spot = 1,
        Directional = 2
    };
    struct Light {
        Light() = default;
        Light(LightType type, DirectX::XMFLOAT3 color, float range, LightInfo info)
            : type(type), color(color), range(range), lightInfo(info) {
        }
        LightType type;
        DirectX::XMFLOAT3 color;
        float range; // Point/spot: where the falloff reaches zero (LightInfo::range).
        LightInfo lightInfo;
    };

    // What the last frame was rendered with, apart from what Camera::info keeps: ingestion replaces info.unjitteredProjection.
    struct RenderedCamera {
        bool valid = false;
        uint32_t historySerial = 0;
        DirectX::XMMATRIX unjitteredProjection = DirectX::XMMatrixIdentity();
    };

    struct Camera {
        Camera() = default;
        Camera(float aspect, float fov, float zNear, float zFar, const CameraInfo& info) : aspect(aspect), fov(fov), zNear(zNear), zFar(zFar), info(info) {}
        float aspect;
        float fov;
        float zNear;
        float zFar;
        DirectX::XMFLOAT2 jitterPixelSpace = {};
        DirectX::XMFLOAT2 jitterNDC = {};
        CameraInfo info;
        // The scene's side of Scene::RequestHistoryReset: each request raises it.
        uint32_t historySerial = 0;

        // The renderer's side, written once per frame by AdvanceCameraHistory (Scene/Views/CameraHistory.h).
        // This frame shares nothing with the one before: temporal passes start their history over.
        bool cut = false;
        RenderedCamera rendered;
    };

    struct ExternalCameraMatrices {
        CameraInfo info;
    };

    struct PrimaryCamera {};

    struct ProjectionMatrix {
        ProjectionMatrix() : matrix(DirectX::XMMatrixIdentity()) {}
        ProjectionMatrix(const DirectX::XMMATRIX& matrix) : matrix(matrix) {}
        ProjectionMatrix(const DirectX::XMFLOAT4X4& matrix) : matrix(DirectX::XMLoadFloat4x4(&matrix)) {}
        DirectX::XMMATRIX matrix;
    };

    struct FrustumPlanes {
        FrustumPlanes() = default;
        FrustumPlanes(std::vector<std::array<ClippingPlane, 6>> frustumPlanes)
            : frustumPlanes(std::move(frustumPlanes)) {
        }
        std::vector<std::array<ClippingPlane, 6>> frustumPlanes;
    };

    struct GlobalMeshLibrary {
        std::unordered_map<uint64_t, std::weak_ptr<Mesh>> meshes;
        uint64_t generation = 0;
    };

    struct DrawStats {
        uint32_t numDrawsInScene = 0;
        std::unordered_map<DrawWorkloadKey, uint32_t, DrawWorkloadKey::Hasher> numDrawsPerTechnique;
    };

    struct Skinned {};
    struct SkinningPassEligible {};

    struct Active {};
    struct Animated {};
    struct SkipShadowPass {};

    /// Added to entities whose local Position/Rotation/Scale was modified.
    /// Propagated to descendants before the transform system runs.
    struct TransformDirty {};

    /// Set by the transform system on entities whose world Matrix was recomputed this frame.
    /// Consumed by the snapshot export to identify changed entities.
    struct TransformUpdatedThisFrame {};

    /// Set when render-facing non-transform data changed.
    /// Consumed and cleared by the scene snapshot export.
    struct RenderBridgeContentDirty {};

    struct RenderBridgeSceneDiff {
        std::vector<uint64_t> removedRenderableIDs;
        std::vector<uint64_t> removedCameraIDs;
        std::vector<uint64_t> removedLightIDs;
        uint64_t generation = 0;
    };

    struct RenderBridgeDirtyState {
        bool renderables = true;
        bool cameras = true;
        bool lights = true;
    };

    struct Name {
        Name() = default;
        Name(std::string name) : name(std::move(name)) {}
        Name(const char* name) : name(name) {}
        std::string name;
    };

    struct MeshInstances {
        MeshInstances() = default;
        MeshInstances(std::vector<std::shared_ptr<MeshInstance>> instances)
            : meshInstances(std::move(instances)) {
        }
        std::vector<std::shared_ptr<MeshInstance>> meshInstances;
        uint64_t generation = 0;

        void BumpGeneration() { ++generation; }
    };

    struct InstanceTransforms {
        std::vector<Matrix> transforms;
        std::vector<uint32_t> meshInstanceTransformIndices;
        uint64_t generation = 0;

        void BumpGeneration() { ++generation; }
    };

    // A model part's placement within its model, applied before the entity's position, rotation and scale. A matrix, because a
    // rotated node under a stretched parent has a shear that those three cannot state. With instances, each has its own, and
    // the transform system writes their world transforms to the entity's InstanceTransforms.
    struct PartPlacement {
        Matrix matrix;
        std::vector<Matrix> instances;
    };

} // namespace Components
