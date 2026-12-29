#include "Runtime/Device/DeviceManager.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <string>

#include <spdlog/spdlog.h>
#include <rhi_debug.h>
#include <rhi_interop_dx12.h>
#include <rhi_interop_vulkan.h>

#include "Runtime/Settings/SettingsManager.h"
#include <BasicRenderer/Diagnostics/NvPerfIntegration.h>
#include <OpenRenderGraph/DeviceMemory.h>

namespace br {

namespace {
void LogInstrumentationDiagnostics(rhi::Device device) {
    auto diagnostics = rhi::debug::GetInstrumentationDiagnostics(device);
    for (const auto& diagnostic : diagnostics) {
        switch (diagnostic.severity) {
        case rhi::DebugInstrumentationDiagnosticSeverity::Info:
            spdlog::info("DeviceManager ReShape diagnostic: {}", diagnostic.message);
            break;
        case rhi::DebugInstrumentationDiagnosticSeverity::Warning:
            spdlog::warn("DeviceManager ReShape diagnostic: {}", diagnostic.message);
            break;
        case rhi::DebugInstrumentationDiagnosticSeverity::Error:
        default:
            spdlog::error("DeviceManager ReShape diagnostic: {}", diagnostic.message);
            break;
        }
    }
}

bool IsStreamlineDisabledByEnvironment() {
    char* value = nullptr;
    size_t len = 0;
    if (_dupenv_s(&value, &len, "BASICRENDERER_DISABLE_STREAMLINE") != 0 || value == nullptr) {
        return false;
    }
    const bool disabled = value[0] == '1' || value[0] == 't' || value[0] == 'T' || value[0] == 'y' || value[0] == 'Y';
    free(value);
    return disabled;
}

bool IsTruthyEnvironmentValue(const char* name) {
    char* value = nullptr;
    size_t len = 0;
    if (_dupenv_s(&value, &len, name) != 0 || value == nullptr) {
        return false;
    }

    std::string text(value);
    free(value);
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text == "1" || text == "true" || text == "yes" || text == "on";
}

bool IsNvPerfCaptureRequestedByEnvironment() {
    return IsTruthyEnvironmentValue("BASICRENDERER_NVPERF_CAPTURE");
}

bool IsMultiRHIRequested() {
    return IsTruthyEnvironmentValue("BASICRENDERER_MULTI_RHI");
}

bool IsNvPerfD3D12DebugLayerAllowedByEnvironment() {
    return IsTruthyEnvironmentValue("BASICRENDERER_NVPERF_ALLOW_D3D12_DEBUG_LAYER");
}

bool IsDiagnosticsBuild() {
#if BUILD_TYPE == BUILD_TYPE_DEBUG //|| BUILD_TYPE == BUILD_TYPE_RELEASE_DEBUG
    return true;
#else
    return false;
#endif
}

std::string GetEnvironmentString(const char* name) {
    char* value = nullptr;
    size_t len = 0;
    if (_dupenv_s(&value, &len, name) != 0 || value == nullptr) {
        return {};
    }

    std::string result(value);
    free(value);
    return result;
}

std::string NormalizeBackendName(std::string value) {
    value.erase(std::remove_if(value.begin(), value.end(), [](unsigned char ch) { return std::isspace(ch) != 0 || ch == '-' || ch == '_'; }), value.end());
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return value;
}

rhi::Backend ParseBackendName(const std::string& value, rhi::Backend fallback) {
    const std::string normalized = NormalizeBackendName(value);
    if (normalized == "vulkan" || normalized == "vk") {
        return rhi::Backend::Vulkan;
    }
    if (normalized == "d3d12" || normalized == "dx12" || normalized == "direct3d12") {
        return rhi::Backend::D3D12;
    }
    return fallback;
}

rhi::Backend GetRequestedBackend() {
    rhi::Backend backend = backend = SettingsManager::GetInstance().getSettingGetter<rhi::Backend>("rhiBackend")();

    const std::string envBackend = GetEnvironmentString("BASICRENDERER_RHI_BACKEND");
    if (!envBackend.empty()) {
        backend = ParseBackendName(envBackend, backend);
    }

    return backend;
}
}

DeviceManager& DeviceManager::GetInstance() {
    static DeviceManager instance;
    return instance;
}

void DeviceManager::Initialize() {
    // Loading makes many versions of small buffers at once. In 64 MiB blocks a few kept ones held most of that peak.
    org::memory::SetSharedBlockBytes(16ull << 20);
    auto& settingsManager = SettingsManager::GetInstance();
    auto numFramesInFlight = settingsManager.getSettingGetter<uint8_t>("numFramesInFlight")();
    bool enableStreamline = !IsStreamlineDisabledByEnvironment();
    try {
        enableStreamline = settingsManager.getSettingGetter<bool>("enableStreamline")();
    }
    catch (const std::exception&) {
        enableStreamline = !IsStreamlineDisabledByEnvironment();
    }
    if (IsStreamlineDisabledByEnvironment()) {
        enableStreamline = false;
    }

    bool enableDebug = IsDiagnosticsBuild() || IsTruthyEnvironmentValue("BASICRENDERER_VULKAN_VALIDATION");
    // Allow an explicit false value to override diagnostics-build defaults.
    // This is useful for isolating validation-layer/driver interactions while
    // retaining validation by default for RelWithDebInfo development builds.
    const std::string validationSetting = GetEnvironmentString("BASICRENDERER_VULKAN_VALIDATION");
    if (!validationSetting.empty() && !IsTruthyEnvironmentValue("BASICRENDERER_VULKAN_VALIDATION")) {
        enableDebug = false;
    }
    const bool nvPerfCaptureRequested =
        IsNvPerfCaptureRequestedByEnvironment() ||
        telemetry::nvperf::CaptureConfigured();
    if (enableDebug && nvPerfCaptureRequested && !IsNvPerfD3D12DebugLayerAllowedByEnvironment()) {
        spdlog::info("DeviceManager::Initialize disabling D3D12 debug layer for NVPerf capture");
        enableDebug = false;
    }

    bool enableRuntimeInstrumentation = false;
    bool enableSynchronousRecording = false;
    bool enableTexelAddressing = true;
    try {
        enableRuntimeInstrumentation = settingsManager.getSettingGetter<bool>("enableReShape")();
    }
    catch (const std::exception&) {
        enableRuntimeInstrumentation = false;
    }
    if (IsTruthyEnvironmentValue("BASICRENDERER_RESHAPE_ENABLE")) {
        enableRuntimeInstrumentation = true;
    }

#if !BASICRHI_ENABLE_RESHAPE
    enableRuntimeInstrumentation = false;
#endif

    try {
        enableSynchronousRecording = settingsManager.getSettingGetter<bool>("reshapeSynchronousRecording")();
    }
    catch (const std::exception&) {
        enableSynchronousRecording = false;
    }
    if (IsTruthyEnvironmentValue("BASICRENDERER_RESHAPE_SYNCHRONOUS_RECORDING")) {
        enableSynchronousRecording = true;
    }

    try {
        enableTexelAddressing = settingsManager.getSettingGetter<bool>("reshapeTexelAddressing")();
    }
    catch (const std::exception&) {
        enableTexelAddressing = true;
    }

	const bool multiRHI = IsMultiRHIRequested();
	const rhi::Backend backend = GetRequestedBackend();
	if ((multiRHI || backend == rhi::Backend::Vulkan) && enableStreamline) {
		// Multi-RHI: Streamline wraps the D3D12 device and queues. External-memory
		// handles must be created from the native device, so keep the experimental
		// multi-device path free of proxy ownership ambiguity.
		// Vulkan: upscaling is forced off (see UpscalingManager), and initializing
		// Streamline corrupts the process heap during startup.
		spdlog::info("DeviceManager::Initialize disabling Streamline: multiRHI={} backend={}", multiRHI, static_cast<uint32_t>(backend));
		enableStreamline = false;
		try {
			settingsManager.getSettingSetter<bool>("enableStreamline")(false); // UpscalingManager reads this.
		}
		catch (const std::exception&) {
			// Not registered in this process, so nothing else reads it.
		}
	}

    spdlog::info(
        "DeviceManager::Initialize enableStreamline={} enableDebug={} enableReShape={} reshapeSync={} reshapeTexel={} framesInFlight={}",
        enableStreamline,
        enableDebug,
        enableRuntimeInstrumentation,
        enableSynchronousRecording,
        enableTexelAddressing,
        numFramesInFlight);

    const rhi::DeviceCreateInfo createInfo{
        .backend = backend,
        .framesInFlight = numFramesInFlight,
        .enableDebug = enableDebug,
        .enableExternalInterop = multiRHI,
        .instrumentation = {
            .enableRuntimeInstrumentation = enableRuntimeInstrumentation,
            .enableSynchronousRecording = enableSynchronousRecording,
            .enableTexelAddressing = enableTexelAddressing,
        },
        .enablePreviewRayTracing = true,
    };

    const rhi::Result createResult = backend == rhi::Backend::Vulkan
        ? rhi::CreateVulkanDevice(createInfo, m_device, enableStreamline)
        : rhi::CreateD3D12Device(createInfo, m_device, enableStreamline);

    if (!rhi::IsOk(createResult) || !m_device) {
        spdlog::error("DeviceManager::Initialize failed to create backend {} result={}", static_cast<uint32_t>(backend), static_cast<uint32_t>(createResult));
        m_backend = rhi::Backend::Null;
        return;
    }

    m_backend = backend;

    m_graphicsQueue = m_device->GetQueue(rhi::QueueKind::Graphics);
    m_computeQueue = m_device->GetQueue(rhi::QueueKind::Compute);
    m_copyQueue = m_device->GetQueue(rhi::QueueKind::Copy);

    if (multiRHI) {
        const uint64_t adapterLuid = backend == rhi::Backend::D3D12
            ? rhi::dx12::get_adapter_luid(m_device.Get())
            : rhi::vulkan::get_adapter_luid(m_device.Get());
        if (adapterLuid == 0) {
            spdlog::error("DeviceManager::Initialize multi-RHI adapter does not expose a valid Windows LUID");
            Cleanup();
            return;
        }
        m_peerBackend = backend == rhi::Backend::D3D12 ? rhi::Backend::Vulkan : rhi::Backend::D3D12;
        rhi::DeviceCreateInfo peerInfo = createInfo;
        peerInfo.backend = m_peerBackend;
        peerInfo.enableExternalInterop = true;
        peerInfo.adapterLuid = adapterLuid;
        peerInfo.requireAdapterLuid = true;
        peerInfo.instrumentation = {};
        const rhi::Result peerResult = m_peerBackend == rhi::Backend::Vulkan
            ? rhi::CreateVulkanDevice(peerInfo, m_peerDevice, false)
            : rhi::CreateD3D12Device(peerInfo, m_peerDevice, false);
        if (!rhi::IsOk(peerResult) || !m_peerDevice) {
            spdlog::error("DeviceManager::Initialize failed to create multi-RHI peer backend {} result={}",
                static_cast<uint32_t>(m_peerBackend), static_cast<uint32_t>(peerResult));
            Cleanup();
            return;
        }
        spdlog::info("DeviceManager multi-RHI enabled primary={} peer={} adapterLuid=0x{:016X}",
            static_cast<uint32_t>(m_backend), static_cast<uint32_t>(m_peerBackend), adapterLuid);
    }

    telemetry::nvperf::LogStartupProbe(m_backend, m_device.Get(), m_graphicsQueue);

    rhi::DebugInstrumentationCapabilities instrumentationCapabilities{};
    if (rhi::IsOk(rhi::debug::GetInstrumentationCapabilities(m_device.Get(), instrumentationCapabilities))) {
        spdlog::info(
            "DeviceManager::Initialize ReShape caps buildEnabled={} installSupported={} globalSupported={} syncSupported={} featureCount={}",
            instrumentationCapabilities.backendBuildEnabled,
            instrumentationCapabilities.installSupported,
            instrumentationCapabilities.globalInstrumentationSupported,
            instrumentationCapabilities.synchronousRecordingSupported,
            instrumentationCapabilities.featureCount);
    }

        rhi::DebugInstrumentationState instrumentationState{};
        if (rhi::IsOk(rhi::debug::GetInstrumentationState(m_device.Get(), instrumentationState))) {
            spdlog::info(
                "DeviceManager::Initialize ReShape state requested={} active={} sync={} texel={} featureMask=0x{:X}",
                instrumentationState.requested,
                instrumentationState.active,
                instrumentationState.synchronousRecording,
                instrumentationState.texelAddressingEnabled,
                instrumentationState.globalFeatureMask);
        }

        auto instrumentationFeatures = rhi::debug::GetInstrumentationFeatures(m_device.Get());
        spdlog::info("DeviceManager::Initialize ReShape queried feature count={}", instrumentationFeatures.size());
        for (const auto& feature : instrumentationFeatures) {
            spdlog::info(
                "DeviceManager::Initialize ReShape feature bit=0x{:X} name='{}' description='{}'",
                feature.featureBit,
                feature.name,
                feature.description);
        }

        if (const std::string featureMaskText = GetEnvironmentString("BASICRENDERER_RESHAPE_GLOBAL_FEATURE_MASK");
            !featureMaskText.empty()) {
            char* end = nullptr;
            const auto featureMask = std::strtoull(featureMaskText.c_str(), &end, 0);
            if (end != featureMaskText.c_str() && *end == '\0') {
                const auto maskResult = rhi::debug::SetGlobalInstrumentationMask(m_device.Get(), featureMask);
                spdlog::info(
                    "DeviceManager::Initialize ReShape environment feature mask=0x{:X} result={}",
                    featureMask,
                    static_cast<std::uint32_t>(maskResult));
            } else {
                spdlog::warn(
                    "DeviceManager::Initialize ignored invalid BASICRENDERER_RESHAPE_GLOBAL_FEATURE_MASK='{}'",
                    featureMaskText);
            }
        }

        if (enableRuntimeInstrumentation && instrumentationState.active && instrumentationFeatures.empty()) {
            spdlog::warn("DeviceManager::Initialize requested ReShape instrumentation, but no backend features were discovered after startup queries.");
        }

        LogInstrumentationDiagnostics(m_device.Get());

    CheckGPUFeatures();
}

void DeviceManager::Cleanup() {
    m_graphicsQueue.Reset();
    m_computeQueue.Reset();
    m_copyQueue.Reset();
    m_backend = rhi::Backend::Null;
    m_peerBackend = rhi::Backend::Null;
    m_meshShadersSupported = false;
    m_workGraphsSupported = false;
    m_rayTracingFeatures = {};
    m_rayTracingSupported = false;
    m_clodRayTracingSupported = false;
    m_pathTracingUnsupportedReason = "no device";

    if (m_device) {
        m_device.Reset();
    }
    if (m_peerDevice) {
        m_peerDevice.Reset();
    }
}

void DeviceManager::DisableCLodRayTracing(std::string reason) {
    if (!m_clodRayTracingSupported) return;
    m_clodRayTracingSupported = false;
    spdlog::warn("DeviceManager clustered ray tracing turned off: {}", reason);
    if (m_pathTracingUnsupportedReason.empty()) m_pathTracingUnsupportedReason = std::move(reason);
}

void DeviceManager::CheckGPUFeatures() {
    m_meshShadersSupported = false;
    m_workGraphsSupported = false;
    m_rayTracingFeatures = {};
    m_rayTracingSupported = false;
    m_clodRayTracingSupported = false;
    m_pathTracingUnsupportedReason = "no device";
    if (!m_device) {
        return;
    }

    MeshShaderFeatureInfo meshShaderFeatures{};
    if (rhi::IsOk(m_device->QueryFeatureInfo(&meshShaderFeatures.header))) {
        m_meshShadersSupported = meshShaderFeatures.meshShader;
        spdlog::info(
            "DeviceManager mesh shader caps meshShader={} taskShader={} derivatives={}",
            meshShaderFeatures.meshShader,
            meshShaderFeatures.taskShader,
            meshShaderFeatures.derivatives);
    }

    WorkGraphFeatureInfo workGraphFeatures{};
    if (rhi::IsOk(m_device->QueryFeatureInfo(&workGraphFeatures.header))) {
        m_workGraphsSupported = workGraphFeatures.computeNodes;
    }

    RayTracingFeatureInfo rayTracingFeatures{};
    if (rhi::IsOk(m_device->QueryFeatureInfo(&rayTracingFeatures.header))) {
        m_rayTracingFeatures = rayTracingFeatures;
        m_rayTracingSupported = rayTracingFeatures.pipeline && rayTracingFeatures.accelerationStructure;
        m_clodRayTracingSupported = m_rayTracingSupported
            && rayTracingFeatures.gpuRtasOperations
            && rayTracingFeatures.clusterAccelerationStructure
            && rayTracingFeatures.maxClusterVertices > 0u
            && rayTracingFeatures.maxClusterTriangles > 0u;

        spdlog::info(
            "DeviceManager RT caps pipeline={} rayQuery={} indirect={} gpuRtas={} clusters={} backendTier={} maxClusterVerts={} maxClusterTris={}",
            rayTracingFeatures.pipeline,
            rayTracingFeatures.rayQuery,
            rayTracingFeatures.indirect,
            rayTracingFeatures.gpuRtasOperations,
            rayTracingFeatures.clusterAccelerationStructure,
            static_cast<uint32_t>(rayTracingFeatures.backendTier),
            rayTracingFeatures.maxClusterVertices,
            rayTracingFeatures.maxClusterTriangles);
    }
    // OP10.8: BR_DISABLE_CLOD_RAY_TRACING=1 runs as on a GPU without clustered ray tracing (the no-RT launch of the materials gate:
    // screen-space subsurface, no path tracer, no ray traced shadows or reflections).
    if (const char* disable = std::getenv("BR_DISABLE_CLOD_RAY_TRACING"); disable && std::string(disable) == "1" && m_clodRayTracingSupported) {
        m_clodRayTracingSupported = false;
        spdlog::info("DeviceManager clustered ray tracing disabled by BR_DISABLE_CLOD_RAY_TRACING");
    }

    if (m_backend != rhi::Backend::D3D12) m_pathTracingUnsupportedReason = "needs the D3D12 backend";
    else if (!m_clodRayTracingSupported) m_pathTracingUnsupportedReason = "needs clustered ray tracing (DXR 2 clusters)";
    else if (!m_rayTracingFeatures.indirect) m_pathTracingUnsupportedReason = "needs indirect ray dispatch";
    else if (!m_rayTracingFeatures.shaderExecutionReordering) m_pathTracingUnsupportedReason = "needs shader execution reordering (shader model 6.9)";
    else m_pathTracingUnsupportedReason.clear();
    spdlog::info("DeviceManager path tracing {}{}", GetPathTracingSupported() ? "supported" : "unsupported: ",
        m_pathTracingUnsupportedReason);
}

}
