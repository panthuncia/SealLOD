#include "VirtualGeometry/Rasterization/RenderPasses/ClearDeepVisibilityPass.h"
#include "Render/PassBuilders.h"

#include <vector>

#include "Scene/Views/ViewManager.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h"
#include "BasicRenderer/Extensions/RenderContext.h"
#include "Render/Runtime/UploadTypes.h"
#include "Resources/Buffers/Buffer.h"
#include "Resources/PixelBuffer.h"
#include "VirtualGeometry/GraphIntegration/CLodViewTables.h"

ClearDeepVisibilityPass::ClearDeepVisibilityPass(
    std::shared_ptr<org::Buffer> deepVisibilityCounterBuffer,
    std::shared_ptr<org::Buffer> deepVisibilityOverflowCounterBuffer,
    std::shared_ptr<org::Buffer> deepVisibilityStatsBuffer)
    : m_deepVisibilityCounterBuffer(std::move(deepVisibilityCounterBuffer))
    , m_deepVisibilityOverflowCounterBuffer(std::move(deepVisibilityOverflowCounterBuffer))
    , m_deepVisibilityStatsBuffer(std::move(deepVisibilityStatsBuffer)) {
}

ClearDeepVisibilityBindings ClearDeepVisibilityPass::Declare(org::PassBuilder& declaration)
{
    auto* builder = &declaration;
    builder->UnorderedAccess(
        m_deepVisibilityCounterBuffer,
        m_deepVisibilityOverflowCounterBuffer,
        m_deepVisibilityStatsBuffer);
    ClearDeepVisibilityBindings bindings;
    bindings.headPointers.reserve(m_headPointerTextures.size());
    for (auto& texture : m_headPointerTextures) {
        auto clear = builder->UnorderedAccessClear(texture);
        bindings.headPointers.push_back({clear.View(0), clear.View(1)});
    }
    return bindings;
}



void ClearDeepVisibilityPass::Update(const org::UpdateExecutionContext& executionContext)
{
    auto* updateContext = executionContext.hostData->Get<UpdateContext>();
    auto& context = *updateContext;

    const uint32_t zero = 0u;
    if (m_deepVisibilityCounterBuffer) {
        UploadBufferData(&zero, sizeof(uint32_t), org::runtime::UploadTarget::FromShared(m_deepVisibilityCounterBuffer), 0);
    }
    if (m_deepVisibilityOverflowCounterBuffer) {
        UploadBufferData(&zero, sizeof(uint32_t), org::runtime::UploadTarget::FromShared(m_deepVisibilityOverflowCounterBuffer), 0);
    }
    if (m_deepVisibilityStatsBuffer) {
        const CLodDeepVisibilityStats zeroStats{};
        UploadBufferData(&zeroStats, sizeof(CLodDeepVisibilityStats), org::runtime::UploadTarget::FromShared(m_deepVisibilityStatsBuffer), 0);
    }

    std::vector<std::shared_ptr<org::PixelBuffer>> headPointerTextures;
    for (const auto& view : CLodViews(context))
        if (view.visibility && view.deepVisibilityHeads)
            headPointerTextures.push_back(view.deepVisibilityHeads);

    m_declaredResourcesChanged = m_headPointerTextures != headPointerTextures;
    m_headPointerTextures = std::move(headPointerTextures);
}

bool ClearDeepVisibilityPass::DeclaredResourcesChanged() const
{
    return m_declaredResourcesChanged;
}

void ClearDeepVisibilityPass::Record(const ClearDeepVisibilityBindings& bindings, org::PassRecordContext& context) {
    for (const auto& clear : bindings.headPointers) {
        br::render::ClearUavUint(context, clear.gpu, clear.cpu, 0xFFFFFFFFu);
    }
}
