#pragma once

#include <array>

#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include "Render/PassBuilders.h"
#include "Pipeline/PipelineState/PSOManager.h"
#include "Pipeline/PipelineState/PipelineDescs.h"
#include "BasicRenderer/Extensions/Buffers/LazyDynamicStructuredBuffer.h"
#include "BasicRenderer/Extensions/RenderContext.h"
#include "Render/MemoryIntrospectionAPI.h"
#include "Utilities/Utilities.h"
#include "../shaders/PerPassRootConstants/luminanceHistogramAverageRootConstants.h"
#include "Pipeline/PassSupport/RecordHelpers.h"
#include "Pipeline/PassSupport/PassRevision.h"
#include "PostProcessing/Exposure/ExposureRange.h"

struct LuminanceHistogramAverageBindings {
    br::PipelineState pipeline;
};
// The adaptation's elapsed time is the per-frame buffer's deltaTime (M6 step 4), so a kept recording of the pass adapts each
// frame too.
struct LuminanceHistogramAverageFrame {
    uint32_t pixelCount = 0;
    bool operator==(const LuminanceHistogramAverageFrame&) const = default;
};

class LuminanceHistogramAveragePass : public org::TypedRenderGraphPass<LuminanceHistogramAveragePass, LuminanceHistogramAverageFrame, LuminanceHistogramAverageBindings> {
public:
    // The luminance exposure has adapted to: this pass reads and writes it each frame. The renderer makes one for every build
    // (FrameBuildInputs::adaptedLuminance). It starts at 0, which no metered luminance is: the first frame takes its own average.
    static std::shared_ptr<org::Resource> CreateAdaptedLuminance() {
        auto adapted = org::LazyDynamicStructuredBuffer<float>::CreateShared(1, "Adapted Luminance", 1, true);
        org::memory::SetResourceUsageHint(*adapted, "Post-Processing resources");
        constexpr float none = 0.0f;
        adapted->AddContiguousRange(&none, 1);
        return adapted;
    }

    // histogram: the graph's new histogram buffer, zeroed before its first frame (from then on the shader zeroes it).
    explicit LuminanceHistogramAveragePass(std::shared_ptr<org::Buffer> histogram = nullptr) : m_histogram(std::move(histogram)) {}

    LuminanceHistogramAverageBindings Declare(org::PassBuilder& builder) {
        builder.PreferQueue(org::QueueKind::Compute).AutomaticQueueAssignment();
        builder.UnorderedAccess(Builtin::PostProcessing::LuminanceHistogram, Builtin::PostProcessing::AdaptedLuminance, "FFX::LPMConstants");
        builder.ConstantBuffer(Builtin::PerFrameBuffer);
        m_pipeline = br::render::DeclarePipeline(br::render::ComputePipeline(
            L"shaders/PostProcessing/LuminanceHistogramAverage.hlsl", L"CSMain", "LuminanceHistogramAverageCS"));
        return {m_pipeline};
    }

    // Staged recordings (M6 step 6): the values the revision names, taken without side effects (RenderGraphPass::TakeFrameValues).
    void TakeFrameValues(const org::UpdateExecutionContext& execution) override {
        if (const auto* context = execution.hostData ? execution.hostData->Get<UpdateContext>() : nullptr) m_renderResolution = context->renderResolution;
    }
    void Revision(std::vector<uint64_t>& out) const {
        br::render::AppendPipelineRevision(out, m_pipeline);
        br::render::AppendRevision(out, m_renderResolution.x);
        br::render::AppendRevision(out, m_renderResolution.y);
    }

    void Initialize() {
        if (!m_histogram) return;
        constexpr std::array<uint32_t, 256> zeros{};
        UploadBufferData(zeros.data(), sizeof(zeros), org::runtime::UploadTarget::FromShared(m_histogram), 0);
    }



    LuminanceHistogramAverageFrame Prepare(const LuminanceHistogramAverageBindings&, const org::PassPrepareContext& preparation) const {
        const auto* context = preparation.preparationData->Get<UpdateContext>();
        return {context->renderResolution.x * context->renderResolution.y};
    }

    static void Record(const LuminanceHistogramAverageBindings& bindings, const LuminanceHistogramAverageFrame& frame,
        org::PassRecordContext& context) {
        br::render::MiscConstants constants{};
        constants[MIN_LOG_LUMINANCE] = as_uint(br::exposure::MinLogLuminance());
        constants[LOG_LUMINANCE_RANGE] = as_uint(br::exposure::LogLuminanceRange());
        constants[NUM_PIXELS] = as_uint(static_cast<float>(frame.pixelCount));
        br::render::DispatchCompute(context, bindings.pipeline, constants, 1);
    }

    void ShutdownPass() {
        // Cleanup if necessary
    }

private:
    std::shared_ptr<org::Buffer> m_histogram;
    br::PipelineState m_pipeline;
    DirectX::XMUINT2 m_renderResolution{};
};
