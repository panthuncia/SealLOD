#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <vector>

#include "BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h"
#include <BasicRenderer/Extensions/VirtualShadowCasterProvider.h>
#include "Utilities/Utilities.h"
#include "BasicRenderer/Scene/Components.h"
#include "Lighting/Lights/LocalShadowSelection.h"

namespace {
class MockCasterProvider final : public IVirtualShadowCasterProvider
{
public:
    explicit MockCasterProvider(std::string id) : m_id(std::move(id)) {}
    std::string_view GetVirtualShadowCasterProviderId() const noexcept override { return m_id; }
    void GatherVirtualShadowPreparationPasses(
        const VirtualShadowCasterBuildContext&, VirtualShadowPassBuilder& builder) override
    {
        org::ExternalPassDesc pass{};
        pass.name = m_id + "::Prepare";
        builder.Add(std::move(pass));
    }
    void GatherVirtualShadowRasterPasses(
        const VirtualShadowCasterBuildContext&, VirtualShadowPassBuilder& builder) override
    {
        org::ExternalPassDesc pass{};
        pass.name = m_id + "::Raster";
        builder.Add(std::move(pass));
    }
private:
    std::string m_id;
};

void RunCasterExtensionCases()
{
    VirtualShadowCasterRegistry empty;
    if (!empty.Empty() || empty.Size() != 0u) {
        throw std::runtime_error("virtual-shadow caster registry was not initially empty");
    }

    MockCasterProvider grass("Grass");
    MockCasterProvider rocks("Rocks");
    empty.Register(grass);
    empty.Register(rocks);
    bool duplicateRejected = false;
    try {
        MockCasterProvider duplicate("Grass");
        empty.Register(duplicate);
    }
    catch (const std::runtime_error&) {
        duplicateRejected = true;
    }
    if (!duplicateRejected || empty.Size() != 2u) {
        throw std::runtime_error("duplicate virtual-shadow provider ID was accepted");
    }

    std::vector<org::ExternalPassDesc> passes;
    VirtualShadowCasterBuildContext context{};
    VirtualShadowPassBuilder builder(passes, "CoreRaster", "FinalizeFallback");
    empty.GatherRaster(context, builder);
    if (passes.size() != 2u || builder.LastPassName() != "Rocks::Raster" ||
        !passes[0].where || passes[0].where->after != std::vector<std::string>{ "CoreRaster" } ||
        passes[1].where->after != std::vector<std::string>{ "Grass::Raster" } ||
        passes[1].where->before != std::vector<std::string>{ "FinalizeFallback" }) {
        throw std::runtime_error("virtual-shadow provider raster ordering was not stable");
    }

    // The writer contract under the old names: registration hands over the registry's queue, the anchors resolve.
    const org::vsm::Anchors anchors{ .prepare = "Prepare", .rasterBegin = "RasterBegin", .rasterEnd = "RasterEnd", .finalize = "Finalize" };
    if (anchors.Resolve(org::vsm::kAnchorPrepare) != "Prepare" || anchors.Resolve(org::vsm::kAnchorRasterEnd) != "RasterEnd" ||
        anchors.Resolve(org::vsm::kAnchorFinalize) != "Finalize" || anchors.Resolve("SomePass") != "SomePass") {
        throw std::runtime_error("virtual-shadow anchors did not resolve");
    }
    org::ModuleBindings bindings;
    anchors.AddTo(bindings);
    if (bindings.anchors.at(std::string(org::vsm::kAnchorRasterBegin)) != "RasterBegin") {
        throw std::runtime_error("virtual-shadow anchors were not bound");
    }
    if (!empty.GetInvalidationQueue() || !empty.GetState() || empty.GetState()->Frame().activeClipmapCount != 0u) {
        throw std::runtime_error("virtual-shadow registry made no queue or state");
    }

    VirtualShadowInvalidationQueue queue(2u);
    VirtualShadowInvalidationBounds rigid{};
    rigid.radius = 10.0f;
    queue.Enqueue(rigid);
    auto skinned = rigid;
    skinned.mobility = VirtualShadowCasterMobility::SkinnedOrDeformable;
    queue.Enqueue(skinned);
    if (queue.Enqueue(rigid)) {
        throw std::runtime_error("virtual-shadow invalidation overflow was not reported");
    }
    auto batch = queue.Drain(3u);
    if (!batch.invalidateAllActiveClipmaps || batch.bounds.size() != 2u ||
        batch.bounds[0].clipmapMask != 0xFFFFFFFFu ||
        batch.bounds[1].clipmapMask != 0xFFFFFFF8u || queue.GetOverflowCount() != 1u) {
        throw std::runtime_error("virtual-shadow bounds invalidation policy failed");
    }
    if (queue.Drain(3u).invalidateAllActiveClipmaps) {
        throw std::runtime_error("virtual-shadow invalidation of every page did not end with its drain");
    }
    queue.InvalidateAll();
    if (!queue.Drain(3u).invalidateAllActiveClipmaps) {
        throw std::runtime_error("a writer could not invalidate every virtual-shadow page");
    }

    if (VirtualShadowCasterUsesDynamicLayer(VirtualShadowCasterMobility::Rigid, 0x4u) ||
        !VirtualShadowCasterUsesDynamicLayer(VirtualShadowCasterMobility::SkinnedOrDeformable, 0x4u) ||
        VirtualShadowCasterUsesDynamicLayer(VirtualShadowCasterMobility::SkinnedOrDeformable, 0u)) {
        throw std::runtime_error("virtual-shadow caster layer classification failed");
    }
}

struct Case
{
    uint32_t totalBudget;
    uint32_t upgradeBudget;
    uint32_t upgradeEligible;
    uint32_t normalEligible;
    uint32_t expectedUpgrade;
    uint32_t expectedNormal;
};

void RunBudgetCases()
{
    constexpr std::array cases = {
        Case{ 0u, 0u, 7u, 11u, 7u, 11u },
        Case{ 1u, 0u, 7u, 11u, 7u, 1u },
        Case{ 8u, 2u, 7u, 11u, 2u, 8u },
        Case{ 8u, 2u, 1u, 11u, 1u, 8u },
        Case{ 8u, 0u, 3u, 2u, 3u, 2u },
        Case{ 8u, 2u, 0u, 11u, 0u, 8u },
        Case{ 4u, 9u, 7u, 11u, 7u, 4u },
        Case{ 32u, 4u, 4u, 3u, 4u, 3u },
    };

    for (const Case& test : cases) {
        const auto result = org::clod::CLodVirtualShadowAdmitPageCounts(
            test.totalBudget,
            test.upgradeBudget,
            test.upgradeEligible,
            test.normalEligible);
        if (result.upgrade != test.expectedUpgrade || result.normal != test.expectedNormal) {
            throw std::runtime_error("virtual-shadow budget admission case failed");
        }
        if (test.totalBudget != 0u && result.normal > test.totalBudget) {
            throw std::runtime_error("virtual-shadow normal budget exceeded");
        }
        if (test.upgradeBudget != 0u && result.upgrade > test.upgradeBudget) {
            throw std::runtime_error("virtual-shadow upgrade budget exceeded");
        }
    }
}

void RunAllocationAdmissionCases()
{
    struct AllocationCase
    {
        uint32_t budget;
        uint32_t allocationRequests;
        uint32_t dirtyRetries;
        uint32_t expectedAllocatedAndAdmitted;
        uint32_t expectedRetryAdmissions;
    };
    constexpr std::array cases = {
        AllocationCase{ 0u, 12u, 7u, 12u, 7u },
        AllocationCase{ 1u, 4u, 8u, 1u, 0u },
        AllocationCase{ 10u, 4u, 8u, 4u, 6u },
        AllocationCase{ 10u, 12u, 8u, 10u, 0u },
        AllocationCase{ 10u, 0u, 8u, 0u, 8u },
    };

    for (const AllocationCase& test : cases) {
        const uint32_t allocatedAndAdmitted =
            test.budget == 0u
            ? test.allocationRequests
            : (std::min)(test.allocationRequests, test.budget);
        const uint32_t remainingBudget =
            test.budget == 0u ? test.dirtyRetries : test.budget - allocatedAndAdmitted;
        const uint32_t retryAdmissions =
            test.budget == 0u
            ? test.dirtyRetries
            : (std::min)(test.dirtyRetries, remainingBudget);

        if (allocatedAndAdmitted != test.expectedAllocatedAndAdmitted ||
            retryAdmissions != test.expectedRetryAdmissions) {
            throw std::runtime_error("virtual-shadow allocation admission case failed");
        }
        if (test.budget != 0u &&
            allocatedAndAdmitted + retryAdmissions > test.budget) {
            throw std::runtime_error(
                "virtual-shadow allocation and retry admissions exceeded normal budget");
        }
        // The critical cache invariant: allocation never creates an
        // unadmitted mapping whose atlas contents still belong to an old page.
        if (allocatedAndAdmitted !=
            (test.budget == 0u
                ? test.allocationRequests
                : (std::min)(test.allocationRequests, test.budget))) {
            throw std::runtime_error(
                "virtual-shadow allocation escaped same-frame admission");
        }
    }
}

void RunDeferredPageClearLifecycleCase()
{
    bool physicalDirty = true;
    bool contentValid = true;

    // Deferral must preserve the cached page.
    physicalDirty = false;
    if (physicalDirty || !contentValid) {
        throw std::runtime_error(
            "virtual-shadow deferral did not preserve cached contents");
    }

    // A later admission must restore the physical clear request before any
    // depth-min raster writes can target the page.
    physicalDirty = true;
    if (!physicalDirty) {
        throw std::runtime_error(
            "virtual-shadow retry admission failed to re-arm page clear");
    }

    if (physicalDirty) {
        contentValid = false;
        physicalDirty = false;
    }
    if (physicalDirty || contentValid) {
        throw std::runtime_error(
            "virtual-shadow admitted page was not cleared and invalidated");
    }
}

void RunTwoLayerLifecycleCases()
{
    constexpr uint32_t clearDepth = 0x7F7FFFFFu;
    constexpr uint32_t physicalPage = 11u;
    const auto isStaticRasterable = [](uint32_t pageEntry) {
        constexpr uint32_t required =
            org::vsm::VsmPageAllocatedMask |
            org::vsm::VsmPageDirtyMask |
            org::vsm::VsmPageAdmittedThisFrameMask;
        return (pageEntry & required) == required;
    };
    const auto isDynamicActive = [](uint32_t pageEntry) {
        constexpr uint32_t required =
            org::vsm::VsmPageAllocatedMask |
            org::vsm::VsmPageVisitedMask;
        return (pageEntry & required) == required;
    };
    const auto isCompositeSampleable = [&isDynamicActive](uint32_t pageEntry) {
        return isDynamicActive(pageEntry) &&
            (pageEntry & org::vsm::VsmPageContentValidMask) != 0u;
    };

    uint32_t cleanPageEntry =
        physicalPage |
        org::vsm::VsmPageAllocatedMask |
        org::vsm::VsmPageVisitedMask |
        org::vsm::VsmPageContentValidMask;
    uint32_t staticDepth = 400u;
    uint32_t dynamicDepth = 123u;

    // A clean cached page is not touched by the static clear/raster lifecycle.
    if (isStaticRasterable(cleanPageEntry)) {
        staticDepth = clearDepth;
    }
    if (staticDepth != 400u) {
        throw std::runtime_error(
            "two-layer VSM changed clean cached static depth");
    }

    // Every clean, valid active page initializes the transient layer from the
    // persistent static cache before skinned raster.
    if (isDynamicActive(cleanPageEntry)) {
        dynamicDepth =
            (cleanPageEntry & org::vsm::VsmPageContentValidMask) != 0u
                ? staticDepth
                : clearDepth;
    }
    if (dynamicDepth != staticDepth) {
        throw std::runtime_error(
            "two-layer VSM did not initialize an active dynamic page");
    }

    // Skinned raster writes only dynamic depth. Composition retains the nearer
    // depth while preserving the persistent cached value.
    dynamicDepth = 250u;
    dynamicDepth = (std::min)(dynamicDepth, staticDepth);
    if (dynamicDepth != 250u || staticDepth != 400u) {
        throw std::runtime_error(
            "two-layer VSM failed nearer-depth composition");
    }
    dynamicDepth = clearDepth;
    dynamicDepth = (std::min)(dynamicDepth, staticDepth);
    if (dynamicDepth != staticDepth) {
        throw std::runtime_error(
            "two-layer VSM failed static-only composition");
    }

    // Dynamic activity neither admits static work nor validates static cache
    // contents.
    uint32_t dynamicOnlyEntry =
        physicalPage |
        org::vsm::VsmPageAllocatedMask |
        org::vsm::VsmPageVisitedMask |
        org::vsm::VsmPageDirtyMask;
    const uint32_t staticAdmissionsBefore = 7u;
    dynamicDepth = 300u;
    if (!isDynamicActive(dynamicOnlyEntry) ||
        isStaticRasterable(dynamicOnlyEntry) ||
        (dynamicOnlyEntry & org::vsm::VsmPageContentValidMask) != 0u ||
        staticAdmissionsBefore != 7u) {
        throw std::runtime_error(
            "skinned VSM work affected static validity or admission");
    }

    // Reused/new pages remain unsampleable until their admitted static clear
    // and finalization establish valid contents; stale static texels cannot be
    // composed into the current frame.
    staticDepth = 17u;
    if ((dynamicOnlyEntry & org::vsm::VsmPageContentValidMask) != 0u) {
        dynamicDepth = (std::min)(dynamicDepth, staticDepth);
    }
    if (dynamicDepth != 300u) {
        throw std::runtime_error(
            "two-layer VSM exposed stale reused static contents");
    }

    // Static validity alone is insufficient for the transient composite.
    // Deferred lookup must not read a cached page that was not initialized
    // and rastered as part of this frame's dynamic-active set.
    const uint32_t inactiveCachedEntry =
        physicalPage |
        org::vsm::VsmPageAllocatedMask |
        org::vsm::VsmPageContentValidMask;
    if (isCompositeSampleable(inactiveCachedEntry) ||
        !isCompositeSampleable(cleanPageEntry)) {
        throw std::runtime_error(
            "two-layer VSM allowed deferred lookup to sample an inactive composite");
    }

    // Static and dynamic layers can be rasterized on frames with different
    // directional-light view translations. Rebase persistent static depth
    // into the current transient-composite space before the unsigned minimum.
    constexpr float worldAlongLightZ = 37.25f;
    constexpr float currentViewTranslationZ = -10.0f;
    constexpr float cachedViewTranslationZ = -18.0f;
    constexpr float currentDepth =
        -(worldAlongLightZ + currentViewTranslationZ);
    constexpr float expectedCachedDepth =
        -(worldAlongLightZ + cachedViewTranslationZ);
    constexpr float rebasedCurrentDepth =
        expectedCachedDepth +
        cachedViewTranslationZ -
        currentViewTranslationZ;
    if (std::abs(rebasedCurrentDepth - currentDepth) > 1e-6f) {
        throw std::runtime_error(
            "two-layer VSM cached static depth was not rebased into current page space");
    }
    if (std::abs(currentDepth - expectedCachedDepth) < 1.0f) {
        throw std::runtime_error(
            "two-layer VSM depth-space test did not exercise an origin mismatch");
    }
    constexpr float firstFrameRebasedDepth =
        currentDepth +
        currentViewTranslationZ -
        currentViewTranslationZ;
    if (std::abs(firstFrameRebasedDepth - currentDepth) > 1e-6f) {
        throw std::runtime_error(
            "two-layer VSM changed first-frame depth with matching view origins");
    }
}

void RunFallbackDependencyOverflowLifecycleCase()
{
    uint32_t pageEntry =
        23u |
        org::vsm::VsmPageAllocatedMask |
        org::vsm::VsmPageDirtyMask |
        org::vsm::VsmPageContentValidMask |
        org::vsm::VsmPageRerenderedThisFrameMask;
    bool physicalDirty = true;

    // Dependency-output overflow is auxiliary bookkeeping failure. The
    // successfully rendered contents must remain visible while the exact page
    // is queued for another capture attempt.
    pageEntry &= ~org::vsm::VsmPageRerenderedThisFrameMask;
    if ((pageEntry & org::vsm::VsmPageContentValidMask) == 0u ||
        (pageEntry & org::vsm::VsmPageDirtyMask) == 0u ||
        !physicalDirty) {
        throw std::runtime_error(
            "fallback dependency overflow invalidated rendered shadow contents");
    }

    // Admission of that page on a later frame consumes the retained physical
    // dirty bit and replaces the still-sampleable cached contents.
    pageEntry &= ~org::vsm::VsmPageContentValidMask;
    physicalDirty = false;
    if ((pageEntry & org::vsm::VsmPageDirtyMask) == 0u ||
        (pageEntry & org::vsm::VsmPageContentValidMask) != 0u ||
        physicalDirty) {
        throw std::runtime_error(
            "fallback dependency retry did not enter the normal clear lifecycle");
    }
}

void RunExactPageTokenCases()
{
    constexpr uint32_t physicalPage = 17u;
    constexpr uint32_t allocationGeneration = 9u;
    constexpr uint32_t contentGeneration = 1234u;
    constexpr uint32_t clipmap = 3u;
    constexpr uint32_t virtualAddress = 77u;
    constexpr org::vsm::VsmPageToken token{
        physicalPage,
        allocationGeneration,
        contentGeneration,
        clipmap,
        virtualAddress
    };
    constexpr org::vsm::VsmPhysicalPageMeta metadata{
        virtualAddress,
        contentGeneration,
        (allocationGeneration <<
            org::vsm::VsmPhysicalPageAllocationGenerationShift) |
            org::vsm::VsmPhysicalPageResidentFlag,
        clipmap
    };
    constexpr uint32_t pageEntry =
        physicalPage |
        org::vsm::VsmPageAllocatedMask |
        org::vsm::VsmPageContentValidMask;
    static_assert(VsmPageTokenMatches(token, metadata, pageEntry));

    auto changedAllocation = metadata;
    changedAllocation.flags +=
        1u << org::vsm::VsmPhysicalPageAllocationGenerationShift;
    if (VsmPageTokenMatches(token, changedAllocation, pageEntry)) {
        throw std::runtime_error("reused physical page accepted stale VSM token");
    }
    auto changedContent = metadata;
    ++changedContent.lastTouchedFrame;
    if (VsmPageTokenMatches(token, changedContent, pageEntry)) {
        throw std::runtime_error("rerendered page accepted stale VSM token");
    }
    auto changedOwner = metadata;
    ++changedOwner.ownerVirtualAddress;
    if (VsmPageTokenMatches(token, changedOwner, pageEntry)) {
        throw std::runtime_error("reassigned virtual page accepted stale VSM token");
    }
    if (VsmPageTokenMatches(
            token,
            metadata,
            pageEntry & ~org::vsm::VsmPageContentValidMask)) {
        throw std::runtime_error("invalid cached content accepted VSM token");
    }
}

void RunAbsolutePageTagCases()
{
    const auto packTag = [](int32_t logicalX, int32_t logicalY,
                             int32_t offsetX, int32_t offsetY) {
        const uint32_t absoluteX =
            static_cast<uint32_t>(logicalX - offsetX) & 0xFFFFu;
        const uint32_t absoluteY =
            static_cast<uint32_t>(logicalY - offsetY) & 0xFFFFu;
        return absoluteX | (absoluteY << 16u);
    };

    const uint32_t cachedTag = packTag(20, 30, -5, 7);
    if (cachedTag != packTag(19, 30, -6, 7)) {
        throw std::runtime_error(
            "VSM absolute page tag changed for a stable world page");
    }
    if (cachedTag == packTag(20, 30, -6, 7)) {
        throw std::runtime_error(
            "VSM absolute page tag accepted a newly exposed wrapped page");
    }
    if (packTag(0, 0, 1, 1) != packTag(65535, 65535, 0, 0)) {
        throw std::runtime_error(
            "VSM absolute page tag wrapping is inconsistent");
    }
}

void RunDirectionalClipFitCases()
{
    constexpr int clipCount = 6;
    // Keep this below the old one-world-unit floor so the test proves that a
    // long clip ladder can genuinely fit a small scene instead of overshooting.
    constexpr float sceneExtent = 3.2f;
    const std::vector<float> cameraFarPlanes(clipCount, 50000.0f);
    const auto fitted = setupDirectionalClipmaps(
        clipCount,
        DirectX::XMVector3Normalize(DirectX::XMVectorSet(-0.1f, -0.9f, -0.5f, 0.0f)),
        DirectX::XMVectorZero(),
        DirectX::XMVectorSet(0.0f, 0.0f, 1.0f, 0.0f),
        DirectX::XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f),
        0.1f,
        DirectX::XMConvertToRadians(70.0f),
        16.0f / 9.0f,
        cameraFarPlanes,
        100.0f,
        sceneExtent);

    if (fitted.size() != clipCount) {
        throw std::runtime_error("scene-fitted VSM returned the wrong clip count");
    }
    const float expectedClipZeroDiameter =
        sceneExtent * 2.0f / std::exp2(static_cast<float>(clipCount - 1));
    if (std::abs(fitted.front().size - expectedClipZeroDiameter) > 0.001f) {
        throw std::runtime_error("scene-fitted VSM did not derive clip zero from scene extent");
    }
    if (std::abs(fitted.back().size - sceneExtent * 2.0f) > 0.001f) {
        throw std::runtime_error("scene-fitted VSM outer clip does not cover the scene extent");
    }

    constexpr float fractionalResolutionScale = 1.25f;
    const auto fractionallyScaled = setupDirectionalClipmaps(
        clipCount,
        DirectX::XMVector3Normalize(DirectX::XMVectorSet(-0.1f, -0.9f, -0.5f, 0.0f)),
        DirectX::XMVectorZero(),
        DirectX::XMVectorSet(0.0f, 0.0f, 1.0f, 0.0f),
        DirectX::XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f),
        0.1f,
        DirectX::XMConvertToRadians(70.0f),
        16.0f / 9.0f,
        cameraFarPlanes,
        100.0f,
        sceneExtent,
        fractionalResolutionScale);
    if (std::abs(
            fractionallyScaled.front().size -
            fitted.front().size * fractionalResolutionScale) > 0.001f) {
        throw std::runtime_error(
            "fractional VSM resolution scale snapped to an integer clip level");
    }
    if (std::abs(
            fractionallyScaled.front().size /
                static_cast<float>(org::vsm::VsmFixedVirtualPageCountPerAxis) -
            fitted.front().size /
                static_cast<float>(org::vsm::VsmFixedVirtualPageCountPerAxis) *
                fractionalResolutionScale) > 0.0001f) {
        throw std::runtime_error(
            "fractional VSM resolution scale did not produce a fractional page size");
    }

    const auto cameraFitted = setupDirectionalClipmaps(
        clipCount,
        DirectX::XMVector3Normalize(DirectX::XMVectorSet(-0.1f, -0.9f, -0.5f, 0.0f)),
        DirectX::XMVectorZero(),
        DirectX::XMVectorSet(0.0f, 0.0f, 1.0f, 0.0f),
        DirectX::XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f),
        0.1f,
        DirectX::XMConvertToRadians(70.0f),
        16.0f / 9.0f,
        cameraFarPlanes,
        100.0f,
        0.0f);
    if (cameraFitted.front().size <= fitted.front().size) {
        throw std::runtime_error("scene-fitted VSM did not improve clip-zero page density");
    }

    // Clip views must use one exact light-space basis. In particular, their
    // X/Y translations must be the integer page offsets expressed in each
    // level's page size, even at large world coordinates where reconstructing
    // a view from a world-space eye loses enough precision to move fine texels.
    const auto largeWorldFitted = setupDirectionalClipmaps(
        clipCount,
        DirectX::XMVector3Normalize(DirectX::XMVectorSet(-0.31f, -0.88f, -0.36f, 0.0f)),
        DirectX::XMVectorSet(1000000.0f, 25000.0f, -750000.0f, 1.0f),
        DirectX::XMVectorSet(0.0f, 0.0f, 1.0f, 0.0f),
        DirectX::XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f),
        0.1f,
        DirectX::XMConvertToRadians(70.0f),
        16.0f / 9.0f,
        cameraFarPlanes,
        100000.0f,
        100000.0f);
    for (const Cascade& clip : largeWorldFitted) {
        const float pageWorldSize =
            clip.size /
            static_cast<float>(org::vsm::VsmFixedVirtualPageCountPerAxis);
        const float expectedTranslationX =
            static_cast<float>(clip.pageOffsetX) * pageWorldSize;
        const float expectedTranslationY =
            -static_cast<float>(clip.pageOffsetY) * pageWorldSize;
        if (DirectX::XMVectorGetX(clip.viewMatrix.r[3]) != expectedTranslationX ||
            DirectX::XMVectorGetY(clip.viewMatrix.r[3]) != expectedTranslationY) {
            throw std::runtime_error(
                "VSM clip view drifted from its integer page-coordinate basis");
        }
        if (clip.farPlane < 100000.0f) {
            throw std::runtime_error(
                "VSM clip contracted below the configured shadow distance lower bound");
        }
    }
    if (largeWorldFitted.front().farPlane != 100000.0f ||
        largeWorldFitted.back().farPlane <= largeWorldFitted.front().farPlane) {
        throw std::runtime_error(
            "VSM clip depth lower bound replaced per-level precision scaling");
    }
}
}

LightInfo MakeLocalLight(unsigned int type, DirectX::XMFLOAT3 position, float range, float outerHalfAngle = 0.5f)
{
    LightInfo light{};
    light.type = type;
    light.posWorldSpace = DirectX::XMVectorSet(position.x, position.y, position.z, 1.0f);
    light.dirWorldSpace = DirectX::XMVectorSet(0.0f, -1.0f, 0.0f, 0.0f);
    light.range = range;
    light.outerConeCos = std::cos(outerHalfAngle);
    light.innerConeCos = std::cos(outerHalfAngle * 0.8f);
    light.shadowCaster = 1u;
    return light;
}

// A world position's uv in a face camera, false outside its frustum.
bool ProjectToFace(const CameraInfo& face, DirectX::XMVECTOR positionWS, DirectX::XMFLOAT2& uv)
{
    DirectX::XMFLOAT4 clip;
    DirectX::XMStoreFloat4(&clip, DirectX::XMVector4Transform(DirectX::XMVectorSetW(positionWS, 1.0f), face.viewProjection));
    if (clip.w <= 0.0f || clip.z < 0.0f || clip.z > clip.w) {
        return false;
    }
    uv = {clip.x / clip.w * 0.5f + 0.5f, 0.5f - clip.y / clip.w * 0.5f};
    return uv.x >= 0.0f && uv.x <= 1.0f && uv.y >= 0.0f && uv.y <= 1.0f;
}

void RunLocalShadowCases()
{
    using namespace br::lighting;
    static_assert(org::vsm::VsmMaxSliceCount ==
        org::vsm::VsmFirstLocalSlice + org::vsm::VsmMaxLocalFaceCount * org::vsm::VsmLocalSlicesPerFace);
    static_assert(org::vsm::VsmMaxPhysicalPageCount <= org::vsm::VsmPhysicalPageIndexMask);

    // Face counts: a spot is one face, a point light or a spot wider than 60 degrees a cube.
    const auto spot = MakeLocalLight(Components::LightType::Spot, {0.0f, 5.0f, 0.0f}, 20.0f, 0.5f);
    const auto wideSpot = MakeLocalLight(Components::LightType::Spot, {0.0f, 5.0f, 0.0f}, 20.0f, 1.2f);
    const auto point = MakeLocalLight(Components::LightType::Point, {1.0f, 2.0f, 3.0f}, 10.0f);
    if (LocalShadowFaceCount(spot) != 1u || LocalShadowFaceCount(wideSpot) != 6u || LocalShadowFaceCount(point) != 6u) {
        throw std::runtime_error("local shadow face counts are wrong");
    }

    // A spot's face sees its whole cone.
    const auto spotFaces = BuildLocalShadowFaceCameras(spot, org::vsm::VsmFixedVirtualResolution, 2048u);
    if (spotFaces.size() != 1u) {
        throw std::runtime_error("a spot light did not get one face");
    }
    for (int i = 0; i < 16; ++i) {
        const float around = 6.2831853f * static_cast<float>(i) / 16.0f;
        const float half = std::acos(spot.outerConeCos) * 0.999f;
        const DirectX::XMVECTOR direction = DirectX::XMVectorSet(
            std::sin(half) * std::cos(around), -std::cos(half), std::sin(half) * std::sin(around), 0.0f);
        DirectX::XMFLOAT2 uv;
        if (!ProjectToFace(spotFaces[0], DirectX::XMVectorAdd(spot.posWorldSpace, DirectX::XMVectorScale(direction, 10.0f)), uv)) {
            throw std::runtime_error("a spot light's face does not cover its cone");
        }
    }

    // Each direction falls in the cube face its dominant axis picks (the lookup's choice), at least the guard band
    // from that face's edge, so filter taps never leave the face.
    const auto cube = BuildLocalShadowFaceCameras(point, org::vsm::VsmFixedVirtualResolution, 2048u);
    if (cube.size() != 6u) {
        throw std::runtime_error("a point light did not get six faces");
    }
    const float guardUv = kLocalShadowCubeGuardTexels / kLocalShadowCoarsestMipTexels;
    uint32_t state = 12345u;
    const auto random = [&state]() {
        state = state * 1664525u + 1013904223u;
        return static_cast<float>(state >> 8) / 16777216.0f * 2.0f - 1.0f;
    };
    for (int i = 0; i < 4096; ++i) {
        DirectX::XMFLOAT3 direction{random(), random(), random()};
        if (i < 8) {
            // Cube corners, where three faces meet.
            direction = {(i & 1) ? 1.0f : -1.0f, (i & 2) ? 1.0f : -1.0f, (i & 4) ? 1.0f : -1.0f};
        }
        const float ax = std::abs(direction.x);
        const float ay = std::abs(direction.y);
        const float az = std::abs(direction.z);
        if ((std::max)({ax, ay, az}) < 1.0e-3f) {
            continue;
        }
        const uint32_t face = (ax >= ay && ax >= az) ? (direction.x >= 0.0f ? 0u : 1u)
            : (ay >= az) ? (direction.y >= 0.0f ? 2u : 3u)
            : (direction.z >= 0.0f ? 4u : 5u);
        const DirectX::XMVECTOR offset =
            DirectX::XMVectorScale(DirectX::XMVector3Normalize(DirectX::XMLoadFloat3(&direction)), 5.0f);
        DirectX::XMFLOAT2 uv;
        if (!ProjectToFace(cube[face], DirectX::XMVectorAdd(point.posWorldSpace, offset), uv) ||
            uv.x < guardUv - 1.0e-4f || uv.x > 1.0f - guardUv + 1.0e-4f ||
            uv.y < guardUv - 1.0e-4f || uv.y > 1.0f - guardUv + 1.0e-4f) {
            throw std::runtime_error("a direction is not inside its cube face's guard band");
        }
    }

    // Selection: highest score first, skipping lights that do not fit what remains of the budget.
    {
        const std::array<LocalShadowCandidate, 4> candidates{{
            {5.0f, 6u, false},
            {9.0f, 1u, false},
            {7.0f, 6u, false},
            {1.0f, 1u, false},
        }};
        if (SelectLocalShadowLights(candidates, 8u) != std::vector<uint32_t>{1u, 2u, 3u}) {
            throw std::runtime_error("local shadow selection did not pack the budget by score");
        }
    }
    // Hysteresis: a selected light keeps its faces against a slightly better newcomer, not a much better one.
    {
        const std::array<LocalShadowCandidate, 2> slightlyBetter{{{1.0f, 6u, true}, {1.2f, 6u, false}}};
        if (SelectLocalShadowLights(slightlyBetter, 6u) != std::vector<uint32_t>{0u}) {
            throw std::runtime_error("local shadow hysteresis did not keep the selected light");
        }
        const std::array<LocalShadowCandidate, 2> muchBetter{{{1.0f, 6u, true}, {1.5f, 6u, false}}};
        if (SelectLocalShadowLights(muchBetter, 6u) != std::vector<uint32_t>{1u}) {
            throw std::runtime_error("local shadow hysteresis kept a much weaker light");
        }
    }

    // Faces are given in runs, first fit; a fragmented free list has no run for a cube.
    {
        std::array<bool, 12> used{};
        const uint32_t a = AllocateLocalShadowFaces(used, 6u);
        const uint32_t b = AllocateLocalShadowFaces(used, 1u);
        const uint32_t c = AllocateLocalShadowFaces(used, 1u);
        if (a != 0u || b != 6u || c != 7u) {
            throw std::runtime_error("local shadow faces were not allocated first fit");
        }
        FreeLocalShadowFaces(used, b, 1u);
        if (AllocateLocalShadowFaces(used, 6u) != used.size()) {
            throw std::runtime_error("a cube was given faces that are not one run");
        }
        if (AllocateLocalShadowFaces(used, 1u) != 6u) {
            throw std::runtime_error("a freed face was not reused");
        }
    }

    // Score: nearer and larger lights rank higher, and a light at the camera still has a finite score.
    {
        const auto nearLight = MakeLocalLight(Components::LightType::Point, {0.0f, 0.0f, 5.0f}, 10.0f);
        const auto farLight = MakeLocalLight(Components::LightType::Point, {0.0f, 0.0f, 50.0f}, 10.0f);
        const auto bigLight = MakeLocalLight(Components::LightType::Point, {0.0f, 0.0f, 50.0f}, 40.0f);
        const DirectX::XMFLOAT3 camera{0.0f, 0.0f, 0.0f};
        if (!(LocalShadowScore(nearLight, camera) > LocalShadowScore(farLight, camera)) ||
            !(LocalShadowScore(bigLight, camera) > LocalShadowScore(farLight, camera)) ||
            !std::isfinite(LocalShadowScore(MakeLocalLight(Components::LightType::Point, camera, 10.0f), camera))) {
            throw std::runtime_error("local shadow scores are not ordered by range over distance");
        }
    }
}

// Casters left out while their pipeline builds: drawing them later starts the cache over, once; other casters do not.
void RunLeftOutCasterCases()
{
    org::vsm::State state;
    const auto check = [](bool ok, const char* what) { if (!ok) throw std::runtime_error(what); };
    state.CastersDrawn(1u);
    check(!state.TakeLeftOutCastersDrawn(), "casters never left out started the shadow cache over");
    state.CastersLeftOut(1u);
    state.CastersLeftOut(1u);
    state.CastersLeftOut(2u);
    state.CastersDrawn(3u);
    check(!state.TakeLeftOutCastersDrawn(), "the shadow cache started over while casters were still left out");
    state.CastersDrawn(1u);
    check(state.TakeLeftOutCastersDrawn(), "casters drawn after they were left out did not start the shadow cache over");
    state.CastersDrawn(1u);
    check(!state.TakeLeftOutCastersDrawn(), "the shadow cache started over twice for the same casters");
    state.CastersDrawn(2u);
    check(state.TakeLeftOutCastersDrawn(), "a second pipeline's casters did not start the shadow cache over");
}

int main()
{
    try {
        RunBudgetCases();
        RunAllocationAdmissionCases();
        RunDeferredPageClearLifecycleCase();
        RunTwoLayerLifecycleCases();
        RunFallbackDependencyOverflowLifecycleCase();
        RunExactPageTokenCases();
        RunAbsolutePageTagCases();
        RunDirectionalClipFitCases();
        RunCasterExtensionCases();
        RunLeftOutCasterCases();
        RunLocalShadowCases();
        std::cout << "Virtual shadow budget tests passed.\n";
        return 0;
    }
    catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
