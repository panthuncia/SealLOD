#pragma once

#include <atomic>
#include <functional>
#include <string>

#include <rhi.h>
#include <rhi_allocator.h>

namespace br {
class DeviceManager {
public:
    static DeviceManager& GetInstance();

    void Initialize();
    void Cleanup();

    rhi::Device GetDevice() const {
        return m_device.Get();
    }

    rhi::Queue GetGraphicsQueue() const {
        return m_graphicsQueue;
    }

    rhi::Queue GetComputeQueue() const {
        return m_computeQueue;
    }

    rhi::Queue GetCopyQueue() const {
        return m_copyQueue;
    }

    rhi::Backend GetBackend() const {
        return m_backend;
    }

    bool IsMultiRHIEnabled() const { return static_cast<bool>(m_peerDevice); }
    rhi::Backend GetPeerBackend() const { return m_peerBackend; }
    rhi::Device GetPeerDevice() const { return m_peerDevice.Get(); }
    rhi::Device GetDevice(rhi::Backend backend) const {
        if (backend == m_backend) return m_device.Get();
        if (backend == m_peerBackend) return m_peerDevice.Get();
        return {};
    }
    rhi::Queue GetPeerQueue(rhi::QueueKind kind) {
        return m_peerDevice ? m_peerDevice->GetQueue(kind) : rhi::Queue{};
    }
    bool GetMeshShadersSupported() const {
        return m_meshShadersSupported;
    }

    // CLod's work graph culling and software raster need them.
    bool GetWorkGraphsSupported() const {
        return m_workGraphsSupported;
    }

    const RayTracingFeatureInfo& GetRayTracingFeatures() const {
        return m_rayTracingFeatures;
    }

    bool GetRayTracingSupported() const {
        return m_rayTracingSupported;
    }

    bool GetCLodRayTracingSupported() const {
        return m_clodRayTracingSupported;
    }
    // The features are there, but the acceleration structures could not be set up. Every reader then renders without ray tracing.
    void DisableCLodRayTracing(std::string reason);

    // What the path tracer needs: clustered ray tracing on D3D12, ray tracing pipelines launched indirectly, and shader
    // execution reordering (shader model 6.9). Opacity micromaps and DLSS Ray Reconstruction are used when present.
    bool GetPathTracingSupported() const {
        return m_pathTracingUnsupportedReason.empty();
    }
    // Empty when it is supported; otherwise the first requirement this device lacks.
    const std::string& GetPathTracingUnsupportedReason() const {
        return m_pathTracingUnsupportedReason;
    }

    // A device-wide wait (WaitIdle) made off the render thread drains the frame host's submission thread first, so the wait covers
    // what the frame handed it. The renderer sets it with its host and clears it at shutdown.
    void SetSubmissionDrain(std::function<void(const char*)> drain) { m_submissionDrain = std::move(drain); }
    void DrainSubmissions(const char* why) const {
        m_submissionDrainCalls.fetch_add(1, std::memory_order_relaxed);
        if (m_submissionDrain) m_submissionDrain(why);
    }
    // DrainSubmissions calls since the start: each is a device-wide wait (Renderer::FrameGuardCounters::deviceWaits).
    uint64_t SubmissionDrainCalls() const noexcept { return m_submissionDrainCalls.load(std::memory_order_relaxed); }

private:
    DeviceManager() = default;
    std::function<void(const char*)> m_submissionDrain;
    mutable std::atomic<uint64_t> m_submissionDrainCalls{ 0 };

    void CheckGPUFeatures();

    rhi::DevicePtr m_device;
    rhi::Queue m_graphicsQueue;
    rhi::Queue m_computeQueue;
    rhi::Queue m_copyQueue;
    rhi::Backend m_backend = rhi::Backend::Null;
    rhi::DevicePtr m_peerDevice;
    rhi::Backend m_peerBackend = rhi::Backend::Null;
    bool m_meshShadersSupported = false;
    bool m_workGraphsSupported = false;
    RayTracingFeatureInfo m_rayTracingFeatures{};
    bool m_rayTracingSupported = false;
    bool m_clodRayTracingSupported = false;
    std::string m_pathTracingUnsupportedReason = "no device";
};
}

using DeviceManager = br::DeviceManager;
