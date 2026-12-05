#pragma once

#include <functional>
#include <memory>
#include <vector>

#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include <ORGModuleServices/Modules/RecordHelpers.h>
#include <ORGModuleServices/Modules/PassRevision.h>
#include <ORGModuleServices/Modules/ModulePipelineService.h>

namespace org { class Buffer; }
namespace org { class UploadInstance; }
namespace clod { struct CLodFrame; }

struct CLodStreamingBeginFrameBindings {
    org::modules::ModulePipeline clearUint;
    org::DeclaredViewToken loadCounter, loadRequestKeys, usedGroupsCounter, usedGroupsBits, sourceMismatchCounter;
    bool hasSourceMismatchCounter = false;
};

class CLodStreamingBeginFramePass : public org::TypedRenderGraphPass<CLodStreamingBeginFramePass,
    org::EmptyPassFrameData, CLodStreamingBeginFrameBindings> {
public:
    CLodStreamingBeginFramePass(
        std::function<org::UploadInstance*()> getUploadInstance,
        std::shared_ptr<org::Buffer> loadCounter,
        std::shared_ptr<org::Buffer> loadRequestKeys,
        std::shared_ptr<org::Buffer> usedGroupsCounter,
        std::shared_ptr<org::Buffer> usedGroupsBits,
        std::shared_ptr<org::Buffer> sourceGroupMismatchCounter,
        std::shared_ptr<org::Buffer> runtimeState,
        std::function<bool(std::vector<uint32_t>&, uint32_t&, org::UploadInstance*)> queueNonResidentBitsUpload,
        std::function<uint32_t(const clod::CLodFrame&)> getActiveGroupScanCount,
        std::function<void()> scheduleStreamingReadbacks,
        std::function<void()> processStreamingRequests);

    CLodStreamingBeginFrameBindings Declare(org::PassBuilder& builder);
    static void Record(const CLodStreamingBeginFrameBindings& bindings, org::PassRecordContext& context);
    void Update(const org::UpdateExecutionContext& executionContext) override;
    // Kept recordings (M6 step 8): the clears are the same every run (Update does the frame's streaming work and uploads).
    void Revision(std::vector<uint64_t>& out) const { org::modules::AppendPipelineRevision(out, m_clearUint); }

private:
    std::shared_ptr<org::Buffer> m_loadCounter;
    std::shared_ptr<org::Buffer> m_loadRequestKeys;
    std::shared_ptr<org::Buffer> m_usedGroupsCounter;
    std::shared_ptr<org::Buffer> m_usedGroupsBits;
    std::shared_ptr<org::Buffer> m_sourceGroupMismatchCounter;
    std::shared_ptr<org::Buffer> m_runtimeState;
    std::function<bool(std::vector<uint32_t>&, uint32_t&, org::UploadInstance*)> m_queueNonResidentBitsUpload;
    std::function<uint32_t(const clod::CLodFrame&)> m_getActiveGroupScanCount;
    std::function<void()> m_scheduleStreamingReadbacks;
    std::function<void()> m_processStreamingRequests;
    std::function<org::UploadInstance*()> m_getUploadInstance;
    std::vector<uint32_t> m_nonResidentBitsUploadScratch;
    org::modules::ModulePipeline m_clearUint;
};
