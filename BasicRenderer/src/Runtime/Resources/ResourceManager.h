#pragma once

#include <wrl.h>
#include <atomic>
#include <memory>
#include <optional>
#include <vector>

#include <rhi.h>

#include "spdlog/spdlog.h"
#include "Utilities/Utilities.h"
#include "Runtime/Device/DeviceManager.h"
#include "../shaders/PerPassRootConstants/lightCullingRootConstants.h"

using namespace Microsoft::WRL;

namespace org { class BufferView; }
class SortedUnsignedIntBuffer;
namespace org { class Buffer; }
namespace org::runtime { class IUploadService; }

class ResourceManager {
public:

    static ResourceManager& GetInstance() {
        static ResourceManager instance;
        return instance;
    }

    void Initialize(std::shared_ptr<org::runtime::IUploadService> uploadService);
    void SetUploadService(std::shared_ptr<org::runtime::IUploadService> uploadService);
    void Cleanup();

    void UpdatePerFrameBuffer(UINT cameraIndex, UINT numLights, UINT sunLightIndex, UINT sunLightSlot, UINT numDirectionalLights, UINT vsmDebugLightIndex, DirectX::XMUINT2 screenRes, const LightGridShape& lightGrid, unsigned int frameIndex, float deltaTime);
    
    std::shared_ptr<org::Buffer>& GetPerFrameBuffer() {
		return m_perFrameBuffer;
    }

	void SetDirectionalCascadeSplits(const std::vector<float>& splits) {
		switch (perFrameCBData.numDirectionalClipmaps) {
        case 1:
            perFrameCBData.shadowCascadeSplits = DirectX::XMVectorSet(splits[0], 0, 0, 0);
            break;
        case 2:
            perFrameCBData.shadowCascadeSplits = DirectX::XMVectorSet(splits[0], splits[1], 0, 0);
            break;
        case 3:
            perFrameCBData.shadowCascadeSplits = DirectX::XMVectorSet(splits[0], splits[1], splits[2], 0);
            break;
        case 4:
            perFrameCBData.shadowCascadeSplits = DirectX::XMVectorSet(splits[0], splits[1], splits[2], splits[3]);
        }
	}

	void SetActiveEnvironmentIndex(unsigned int index) { perFrameCBData.activeEnvironmentIndex = index; }
	void SetOutputType(unsigned int type) { perFrameCBData.outputType = type; }
	void SetTextureImageTableDescriptorIndex(unsigned int index) { perFrameCBData.textureImageTableDescriptorIndex = index; }
	// OP10.7: whether the graph runs the ray traced subsurface pass (PerFrameCB::subsurfaceRayTraced).
	void SetSubsurfaceRayTraced(bool enabled) { perFrameCBData.subsurfaceRayTraced = enabled ? 1u : 0u; }
	// The post of the material program storage this frame binds (0: none). Before UpdatePerFrameBuffer (PerFrameCB::materialValuesChanged).
	void SetMaterialStoragePost(std::uint64_t post) {
		perFrameCBData.materialValuesChanged = post != m_materialStoragePost ? 1u : 0u;
		m_materialStoragePost = post;
	}
	// The frame's thread, after UpdatePerFrameBuffer: whether materials' `time` differs from the last frame's.
	bool MaterialTimeMoved() const { return perFrameCBData.materialTimeSeconds != perFrameCBData.previousMaterialTimeSeconds; }
	// Any thread: holds material programs' `time` at `seconds` (scenarios that compare frames), or lets it run again from there.
	void HoldMaterialTime(std::optional<double> seconds) {
		m_materialTimeHold.store(seconds.value_or(-1.0), std::memory_order_release);
	}

	rhi::Resource GetUAVCounterReset() { return m_uavCounterReset.Get(); }
    
private:
    ResourceManager(){};

    std::shared_ptr<org::Buffer> m_perFrameBuffer;
    UINT8* pPerFrameConstantBuffer;
    PerFrameCB perFrameCBData;
    UINT currentFrameIndex;
    double m_materialTime = 0.0;                    // PerFrameCB::materialTimeSeconds, kept in double
    std::uint64_t m_materialStoragePost = 0;        // SetMaterialStoragePost
    std::atomic<double> m_materialTimeHold{ -1.0 }; // >= 0: the held time (HoldMaterialTime)

    rhi::ResourcePtr m_uavCounterReset;
    std::shared_ptr<org::runtime::IUploadService> m_uploadService;

	int defaultShadowSamplerIndex = -1;

};
