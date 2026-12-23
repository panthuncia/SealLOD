#pragma once

#include <filesystem>

#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include "Pipeline/PassSupport/RecordHelpers.h"
#include "Runtime/Device/DeviceManager.h"
#include "Pipeline/PipelineState/PSOManager.h"
#include "BasicRenderer/Extensions/RenderContext.h"
#include "BasicRenderer/Assets/Texture.h"
#include "Utilities/Utilities.h"
#include "Interfaces/IDynamicDeclaredResources.h"

#include <algorithm>
#include <vector>
#include <span>
#include <utility>
#include "Pipeline/PipelineState/PipelineDescs.h"

struct EnvironmentFilterBindings {
    struct Job {
        org::DeclaredViewToken source;
        uint32_t environmentIndex = 0;
        std::vector<org::DeclaredViewToken> destinationFaces;
        uint32_t baseResolution = 0, mipCount = 0;
    };
    br::PipelineState pipeline;
    std::vector<Job> jobs;
    org::DeclaredViewToken environmentSH; // the sun disc's cone and light, written by EnvironmentSHPass just before
    // The work of each job, in the same order. Executions take work only from it (PreparesOnlyDeclaredWork).
    br::render::EnvironmentPrefilterWorkQueue::Snapshot declared;
};
// Indices into EnvironmentFilterBindings::jobs of the jobs this execution took.
struct EnvironmentFilterFrame {
    std::vector<uint32_t> jobs;
};

class EnvironmentFilterPass : public org::TypedRenderGraphPass<EnvironmentFilterPass,
    EnvironmentFilterFrame, EnvironmentFilterBindings>, public org::IDynamicDeclaredResources {
public:
    // Runs in the environment job graph (EnvironmentJobGraph): it takes its work queue directly.
    EnvironmentFilterPass(br::render::EnvironmentPrefilterWorkQueue work, std::shared_ptr<org::Resource> environmentSH)
        : m_work(std::move(work)), m_environmentSH(std::move(environmentSH)) {}

    EnvironmentFilterBindings Declare(org::PassBuilder& builder) {
        EnvironmentFilterBindings bindings;
        bindings.pipeline = br::render::DeclarePipeline(PipelineDesc());
        bindings.environmentSH = builder.ShaderResource(m_environmentSH).View();
        for (const auto& j : m_pending) {
            if (!j->work.srcCubemap || !j->work.dstPrefilteredCubemap) continue;
            EnvironmentFilterBindings::Job job{};
            job.source = builder.ShaderResource(j->work.srcCubemap).View();
            job.environmentIndex = j->work.environmentIndex;
            job.baseResolution = j->work.baseResolution;
            job.mipCount = j->work.dstPrefilteredCubemap->GetNumUAVMipLevels();
            std::vector<org::UavView> views;
            views.reserve(job.mipCount * 6);
            for (uint32_t mip = 0; mip < job.mipCount; ++mip)
                for (uint32_t face = 0; face < 6; ++face) views.push_back({UINT32_MAX, mip, face});
            auto destination = builder.UnorderedAccess(j->work.dstPrefilteredCubemap, std::span<const org::UavView>(views));
            for (uint32_t view = 0; view < views.size(); ++view) job.destinationFaces.push_back(destination.View(view));
            bindings.jobs.push_back(std::move(job));
            bindings.declared.push_back(j);
        }

        m_declaredResourcesChanged = false;
        return bindings;
    }



    void Update(const org::UpdateExecutionContext&) override {
        auto pending = m_work.Pending();
        if (pending != m_pending) { m_pending = std::move(pending); m_declaredResourcesChanged = true; }
    }

    // Takes only jobs the bindings declare: while a new declaration builds, executions still get the old one. Taking a
    // job leaves the queue's pending work smaller, so the next Update redeclares without it.
    EnvironmentFilterFrame Prepare(const EnvironmentFilterBindings& bindings,
        const org::PassPrepareContext& preparation) {
        EnvironmentFilterFrame frame;
        const auto taken = m_work.ReserveAvailable(bindings.declared, preparation);
        for (const auto& entry : taken)
            frame.jobs.push_back(static_cast<uint32_t>(
                std::find(bindings.declared.begin(), bindings.declared.end(), entry) - bindings.declared.begin()));
        return frame;
    }

    static void Record(const EnvironmentFilterBindings& bindings, const EnvironmentFilterFrame& frame,
        org::PassRecordContext& context) {
        bool bound = false;
        for (const auto index : frame.jobs) {
            const auto& job = bindings.jobs[index];
            const auto src = context.Index(job.source);
            const auto mipCount = job.mipCount;
            for (uint32_t mip = 0; mip < mipCount; ++mip) {
                const auto size = std::max(1u, job.baseResolution >> mip);
                const float roughnessValue = mipCount > 1 ? float(mip) / float(mipCount - 1) : 0.0f;
                const auto roughness = as_uint(roughnessValue);
                const uint32_t samples = PrefilterSampleCount(size, roughnessValue);
                for (uint32_t face = 0; face < 6; ++face) {
                    if (!bound) { context.BindComputePipeline(bindings.pipeline); bound = true; }
                    const std::array<uint32_t, 8> constants{src, context.Index(job.destinationFaces[mip * 6 + face]),
                        face, size, roughness, samples, context.Index(bindings.environmentSH), job.environmentIndex};
                    context.PushConstants(0, constants);
                    context.Commands().Dispatch((size + 7) / 8, (size + 7) / 8, 1);
                }
            }
        }
    }

    // The queue differs from what the pass last declared: until it declares again, the graph keeps the finished work's
    // resources (EnvironmentJobGraph runs on until it has).
    bool DeclarationStale() const { return m_declaredResourcesChanged || m_work.Pending() != m_pending; }
    bool DeclaredResourcesChanged() const override {
        return m_declaredResourcesChanged;
    }
    bool PreparesOnlyDeclaredWork() const noexcept override { return true; }

    // GGX samples per texel of a size x size face at a roughness (OP9.5d): a budget of 2^24 samples a face, from 64 to 65536 a
    // texel. A mirror mip needs one. A rough mip has few texels and a wide lobe, so its texels take many samples: a bright small
    // region stays smooth instead of a few texels' blotches (16 samples a texel did that once the output kept HDR). A sun disc is
    // too small and bright for any of these counts, and is added apart (blurEnvironment.hlsl).
    static uint32_t PrefilterSampleCount(uint32_t size, float roughness) {
        if (roughness <= 0.0f) return 1u;
        const uint64_t texels = uint64_t{ size } * size;
        return static_cast<uint32_t>(std::clamp<uint64_t>((uint64_t{ 1 } << 24) / std::max<uint64_t>(texels, 1u), 64u, 65536u));
    }



private:
    br::render::EnvironmentPrefilterWorkQueue m_work;
    std::shared_ptr<org::Resource> m_environmentSH;
    br::render::EnvironmentPrefilterWorkQueue::Snapshot m_pending;
    bool m_declaredResourcesChanged = true;

    static br::ComputePipelineDesc PipelineDesc() {
        // Static sampler s0 (linear clamp)
        rhi::StaticSamplerDesc s{};
        s.visibility = rhi::ShaderStage::Compute;
        s.set = 0;  // space0
        s.binding = 0;  // s0
        s.arrayCount = 1;
        s.sampler.minFilter = rhi::Filter::Linear;
        s.sampler.magFilter = rhi::Filter::Linear;
        s.sampler.mipFilter = rhi::MipFilter::Linear;
        s.sampler.addressU = rhi::AddressMode::Clamp;
        s.sampler.addressV = rhi::AddressMode::Clamp;
        s.sampler.addressW = rhi::AddressMode::Clamp;

        // Push constants: 8x uint32
        rhi::PushConstantRangeDesc pc{};
        pc.visibility = rhi::ShaderStage::Compute;
        pc.num32BitValues = 8;   // SrcSrv, DstUav, Face, Size, RoughnessBits, SampleCount, EnvironmentSHSrv, EnvironmentIndex
        pc.set = 0;   // space0
        pc.binding = 0;   // b0

        br::PipelineLayoutSpec layout;
        layout.flags = rhi::PipelineLayoutFlags::PF_None;
        layout.pushConstants = {pc};
        layout.staticSamplers = {s};
        layout.name = "EnvFilter.ComputeLayout";

        br::ComputePipelineDesc desc;
        desc.shader = {L"shaders/blurEnvironment.hlsl", L"CSMain", L"cs_6_6"};
        desc.name = "EnvFilter.ComputePSO";
        desc.layout = br::PipelineLayoutRef::Custom(std::move(layout));
        return desc;
    }
};
