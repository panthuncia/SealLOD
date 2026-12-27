#include "Integrations/Hair/BrHairSceneSource.h"

#include "Scene/Objects/MovedObjectRows.h"

#include <BasicRenderer/Assets/Geometry/MeshInstance.h>
#include <BasicRenderer/Extensions/MeshCollisionProxy.h>
#include <BasicRenderer/Extensions/RenderContext.h>
#include <BasicRenderer/Extensions/SceneEntityRenderState.h>
#include <BasicRenderer/Renderer.h>
#include <BasicRenderer/Scene/Animation/Skeleton.h>
#include <BasicRenderer/Scene/Components.h>
#include <BasicRenderer/Scene/Scene.h>
#include <BasicRenderer/Streaming/RendererStateArtifacts.h>
#include <BasicRenderer/Streaming/VersionedGpuBuffer.h>

#include <ORGModuleServices/BufferImage.h>

#include <DirectXMath.h>
#include <flecs.h>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <memory>
#include <span>
#include <utility>

namespace br::render {

namespace {

static_assert(sizeof(org::hair::HairMatrix4) == sizeof(DirectX::XMMATRIX), "HairMatrix4 is XMMATRIX's layout");

std::span<const org::hair::HairMatrix4> AsHairMatrices(std::span<const DirectX::XMMATRIX> matrices)
{
    return { reinterpret_cast<const org::hair::HairMatrix4*>(matrices.data()), matrices.size() };
}

// A mesh instance's skeleton (its pose instance), held for as long as hair holds the wrapper.
class BrHairSkeleton final : public org::hair::IHairSkeleton {
public:
    explicit BrHairSkeleton(std::shared_ptr<Skeleton> skeleton) : m_skeleton(std::move(skeleton)) {}
    std::span<const org::hair::HairMatrix4> BoneMatrices() const override { return AsHairMatrices(m_skeleton->GetBoneMatrices()); }
    std::span<const org::hair::HairMatrix4> InverseBindMatrices() const override { return AsHairMatrices(m_skeleton->GetInverseBindMatrices()); }
    std::span<const std::string> BoneNames() const override { return m_skeleton->GetBoneNames(); }

private:
    std::shared_ptr<Skeleton> m_skeleton;
};

std::shared_ptr<const org::hair::IHairSkeleton> WrapSkeleton(std::shared_ptr<Skeleton> skeleton)
{
    return skeleton ? std::make_shared<BrHairSkeleton>(std::move(skeleton)) : nullptr;
}

org::hair::HairMeshProxy ToHairProxy(std::shared_ptr<const br::extensions::MeshCollisionProxy> proxy)
{
    org::hair::HairMeshProxy view;
    view.positions = proxy->positions;
    view.indices = proxy->indices;
    view.joints = proxy->joints;
    view.weights = proxy->weights;
    view.sourceTriangleCount = proxy->sourceTriangleCount;
    view.owner = std::move(proxy);
    return view;
}

// The scene during one scene mutation hook call.
class BrHairSceneQuery final : public org::hair::IHairSceneQuery {
public:
    explicit BrHairSceneQuery(Scene& scene) : m_scene(scene) {}

    // The first entity with this Components::Name; the entity itself when it has Components::MeshInstances, otherwise its first
    // child that has them; its Components::StableSceneID is the handle.
    org::hair::HairSceneTarget FindTarget(std::string_view entityName, bool withMeshProxies) override
    {
        org::hair::HairSceneTarget result;
        flecs::world world = m_scene.GetRoot().world();
        flecs::entity named;
        world.each([&](flecs::entity entity, const Components::Name& name) {
            if (!named.is_valid() && name.name == entityName) named = entity;
        });
        if (!named.is_valid()) return result;
        result.status = org::hair::HairTargetStatus::NoRenderablePart;
        flecs::entity target = named.has<Components::MeshInstances>() ? named : flecs::entity();
        if (!target.is_valid()) {
            named.children([&](flecs::entity child) {
                if (!target.is_valid() && child.has<Components::MeshInstances>()) target = child;
            });
        }
        const auto* stableID = target.is_valid() ? target.try_get<Components::StableSceneID>() : nullptr;
        if (!stableID) return result;
        result.status = org::hair::HairTargetStatus::Found;
        result.handle = stableID->value;
        // The pose of the first mesh instance that has a skin.
        for (const auto& meshInstance : target.get<Components::MeshInstances>().meshInstances) {
            if (meshInstance && meshInstance->HasSkin()) {
                result.skeleton = WrapSkeleton(meshInstance->GetSkin());
                break;
            }
        }
        if (withMeshProxies) {
            for (const auto& meshInstance : target.get<Components::MeshInstances>().meshInstances) {
                if (!meshInstance) continue;
                auto proxy = br::extensions::FindMeshCollisionProxy(meshInstance->GetMesh());
                if (!proxy) continue;
                org::hair::HairTargetMeshProxy mesh;
                mesh.proxy = ToHairProxy(std::move(proxy));
                if (meshInstance->HasSkin()) mesh.skeleton = WrapSkeleton(meshInstance->GetSkin());
                result.meshProxies.push_back(std::move(mesh));
            }
        }
        return result;
    }

private:
    Scene& m_scene;
};

// Copies bytes out of a paged buffer image. False when the range is not in the image.
bool ReadImage(const org::services::BufferImage& image, std::size_t offset, void* out, std::size_t byteCount)
{
    if (offset > image.ByteSize() || byteCount > image.ByteSize() - offset) return false;
    constexpr std::size_t pageBytes = org::services::BufferImage::PageBytes;
    auto* destination = static_cast<std::byte*>(out);
    while (byteCount != 0u) {
        const std::size_t pageIndex = offset / pageBytes;
        const std::size_t inPage = offset % pageBytes;
        const std::size_t count = (std::min)(byteCount, pageBytes - inPage);
        const auto& pages = image.Pages();
        const auto* page = pageIndex < pages.size() ? pages[pageIndex].get() : nullptr;
        if (page && page->size() >= inPage + count) {
            std::memcpy(destination, page->data() + inPage, count);
        } else {
            std::memset(destination, 0, count); // the image is zero where nothing was written
        }
        destination += count;
        offset += count;
        byteCount -= count;
    }
    return true;
}

// The per-object rows a frame's shaders read: the published version's CPU image, with the rows of the objects that moved since
// (MovedObjectUploadPass copies those over it). A PerObjectCB row begins with the model and previous model matrix.
class BrPublishedTransforms final : public org::hair::IHairFrameTransforms {
public:
    BrPublishedTransforms(std::shared_ptr<const org::services::BufferImage> image, std::uint32_t rowStride,
        std::shared_ptr<const br::render::MovedObjectRows> moved)
        : m_image(std::move(image)), m_moved(std::move(moved)), m_rowStride(rowStride) {}

    bool Read(std::uint32_t row, org::hair::HairObjectMatrices& out) const override
    {
        const auto* moved = m_moved ? m_moved->Find(br::render::kObjectPerObjectVariant) : nullptr;
        if (const auto bytes = moved ? moved->Find(row) : std::span<const std::byte>{}; bytes.size() >= sizeof(out)) {
            std::memcpy(&out, bytes.data(), sizeof(out));
            return true;
        }
        return m_rowStride >= sizeof(org::hair::HairObjectMatrices) &&
            ReadImage(*m_image, static_cast<std::size_t>(row) * m_rowStride, &out, sizeof(out));
    }

private:
    std::shared_ptr<const org::services::BufferImage> m_image;
    std::shared_ptr<const br::render::MovedObjectRows> m_moved;
    std::uint32_t m_rowStride = 0u;
};

} // namespace

org::hair::HairSceneSubscription BrHairSceneSource::SubscribeSceneUpdates(std::function<void(org::hair::IHairSceneQuery&)> callback)
{
    auto hook = std::make_shared<br::render::SceneMutationSubscription>(
        m_renderer.AddSceneMutationHook([callback = std::move(callback)](Scene& scene) {
            BrHairSceneQuery query(scene);
            callback(query);
        }));
    return org::hair::HairSceneSubscription([hook] { hook->Reset(); });
}

std::optional<org::hair::HairTargetRenderState> BrHairSceneSource::FindRenderState(org::hair::HairSceneHandle target) const
{
    const auto state = br::extensions::FindSceneEntityRenderState(target);
    if (!state) return std::nullopt;
    org::hair::HairTargetRenderState result;
    result.transformRow = state->perObjectBufferIndex;
    result.skinningInstanceSlot = state->skinningInstanceSlot;
    return result;
}

void BrHairSceneSource::RequestMeshProxies(std::string sourcePathPart, std::uint32_t maxTriangles)
{
    br::extensions::RequestMeshCollisionProxies(std::move(sourcePathPart), maxTriangles);
}

std::vector<org::hair::HairMeshProxy> BrHairSceneSource::FindSourceMeshProxies(std::string_view sourcePathPart) const
{
    std::vector<org::hair::HairMeshProxy> proxies;
    for (auto& proxy : br::extensions::FindMeshCollisionProxies(sourcePathPart)) proxies.push_back(ToHairProxy(std::move(proxy)));
    return proxies;
}

org::hair::HairFrameObjects BrFrameObjects(const UpdateContext& context)
{
    org::hair::HairFrameObjects objects;
    const auto publishedObjects = context.publishedRendererState
        ? context.publishedRendererState->drawRecords.payload.Get<br::render::PublishedObjectBufferState>()
        : nullptr;
    if (const auto version = publishedObjects ? publishedObjects->FindVersion(br::render::kObjectPerObjectVariant) : nullptr) {
        objects.rowCount = version->elementCount;
        if (version->image) objects.transforms = std::make_shared<BrPublishedTransforms>(version->image, version->elementStride, context.movedObjectRows);
    }
    return objects;
}

} // namespace br::render
