#include <iostream>
#include <Windows.h>
#include <windowsx.h>
#include <memory>
#include <spdlog/spdlog.h>
#include <spdlog/sinks/basic_file_sink.h>
#include <imgui.h>
#include <random>
#include <cmath>
#include <thread>
#ifndef USE_PIX
#define USE_PIX 1
#endif
#include <pix3.h>
#include <stacktrace>
#include <sstream>      // ostringstream for formatting
#include <bit>
#include <map>
#include <unordered_map>
#include <vector>
#include <filesystem>
#include <fstream>
#include <optional>
#include <ranges>
#include <set>
#include <nlohmann/json.hpp>
#include <format>
//#include <tracy/Tracy.hpp>
#if BASICRENDERER_HAS_SCRIPTING
#include <BasicRendererScripting/ImGuiScriptGui.h>
#include <BasicRendererScripting/RendererScriptBackend.h>
#include <BasicRendererScripting/ScriptHost.h>
#include <BasicRenderer/Diagnostics/ExternalUi.h>
#include <atomic>
#endif
#include <BasicRenderer/Diagnostics/ControlCommandRegistry.h>
#include <BasicRenderer/Diagnostics/SettingsCommands.h>
#include <BasicRenderer/Diagnostics/MaterialProgramStats.h>
#include <BasicRenderer/Diagnostics/ModulePublicationStats.h>
#include <ExampleMaterialKinds/ExampleKinds.h>
#include <ORGHair/HairCommands.h>
#include <ORGHair/HairExtension.h>
#include "Integrations/Hair/BrHairBindings.h"
#include "Integrations/Hair/BrHairExtension.h"
#include "Integrations/Hair/BrHairSceneSource.h"
#include "Integrations/Hair/BrHairShaderInterfaces.h"
#include "Integrations/ExampleProviders/BrExampleProviders.h"
#include <ExampleMaterialProviders/ExampleProviders.h>
#include "Integrations/ExampleContributor/BrExampleContributor.h"
#include "Integrations/DemoSplats/BrDemoSplats.h"
#include <ORGTerrainRVT/Terrain.h>
#include <ExampleContributor/ExampleContributor.h>
#include <ORGMaterials/MaterialKinds.h>
#include <ORGMaterials/Materials.h>
#include <ORGMaterials/ProviderLibrary.h>
#include "Pipeline/ShaderCompilation/RendererShaderStore.h"
#include <BasicRenderer/Modules/BrModuleHost.h>
#include <ORGModuleServices/Modules/ShaderInterfaceService.h>
#include "Integrations/CLod/BrCLodBindings.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"
#include <ProceduralWindIntegration/BrProceduralWindExtension.h>
#include <ProceduralWindIntegration/BrWindBindings.h>
#include <ProceduralWindIntegration/BrWindShaderInterfaces.h>
#include "Integrations/Transparency/BrOitBindings.h"
#include <ORGTransparency/Samples/OitSampleSpheres.h>

#include <cstdio>

#include "BasicRenderer/Assets/Geometry/Mesh.h"
#include "BasicRenderer/Assets/Geometry/MeshInstance.h"
#include <BasicRenderer/Renderer.h>
#include "BasicRenderer/Assets/Material.h"
#include <BasicRenderer/Assets/MaterialFlags.h>
#include <BasicRenderer/Assets/MaterialOverlay.h>
#include <BasicRenderer/Assets/ClusterLODTypes.h>
#include <ORGClusterLOD/Runtime/CLodVoxelRasterMetrics.h>
#include <ORGClusterLOD/CLodCacheIdentity.h>
#include <ORGClusterLOD/CLodCacheStore.h>
#include <BasicRenderer/Assets/Geometry/VertexLayout.h>
#include <BasicRenderer/Assets/MaterialDescription.h>
#include <BasicRenderer/Assets/TexturePipeline.h>
#include <BasicRenderer/Scene/TerrainTypes.h>
#include <BasicRenderer/Scene/VertexFlags.h>
#include <BasicRenderer/Streaming/SceneAssetRequestService.h>
#include <BasicRenderer/Pipeline/PSOFlags.h>
#include <BasicRenderer/Diagnostics/OutputTypes.h>
#include <BasicRenderer/Pipeline/RendererSettings.h>
#include "BasicRenderer/Diagnostics/CLodTelemetry.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h"
#include <BasicRenderer/Diagnostics/NvPerfIntegration.h>
#include <BasicRenderer/Diagnostics/SamplingControlServer.h>
#include <BasicRenderer/Diagnostics/StatisticalSampler.h>
#include "Resources/Buffers/DynamicBufferBase.h"
#include "Render/RenderGraph/RenderGraph.h"
#include "Runtime/Device/DeviceManager.h"
#include "Runtime/Settings/SettingsManager.h"
#include <BasicRenderer/Assets/USD/USDPreprocess.h>
#include <BasicRenderer/StaticImport/ImportedAssetLibrary.h>
#include <BasicRenderer/Assets/Import/SceneManifest.h>
#include <BasicRenderer/StaticImport/StaticImportRuntime.h>
#include <BasicRenderer/Assets/ShaderArtifactCompilation.h>
#include <BasicRenderer/Runtime/EnvironmentOverrides.h>
#include <BasicRenderer/Runtime/ProcessEnd.h>
#include <BasicRenderer/Streaming/TaskScheduler.h>
#include <ORGClusterLOD/CachePaths.h>
#include <ORGMaterials/Slab/SlabReference.h>
#include <rhi_interop_dx12.h>
#include <d3d12sdklayers.h>
#include "Runtime/Device/RenderDeviceAccess.h"
#include <BasicRenderer/Extensions/SettingAccess.h>
#include <BasicRenderer/Diagnostics/PipelineControl.h>
#include <streambuf>
#include <array>
#include <chrono>
#include <cstring>
#include <limits>
#include <mutex>
#include <DirectXPackedVector.h>
#include <BasicRenderer/Diagnostics/ReadbackCaptures.h>
#include <BasicRenderer/Diagnostics/CLodPixelPick.h>
#include "Render/Runtime/IStatisticsService.h"
#include <BasicRenderer/Assets/MaterialProgramBinding.h>
#if BASICRENDERER_DEMO_HAS_MTLX
#include <ORGMaterials/MaterialsMtlx.h>
#include <ORGMaterials/Graph/MaterialCompiler.h>
#include <ORGMaterials/Graph/MaterialHlsl.h>
#include <ORGMaterials/Graph/MaterialProviders.h>
#include <ORGMaterials/Graph/MaterialReference.h>
#include <ORGMaterials/Slab/SlabFit.h>
#include <ORGMaterials/Slab/SlabRecord.h>
#include <ORGMaterials/Slab/SlabTables.h>
#endif
#include <BasicRenderer/Diagnostics/ReadbackCaptures.h>

class spdlog_streambuf : public std::streambuf {
public:
    explicit spdlog_streambuf(std::shared_ptr<spdlog::logger> logger)
        : _logger(std::move(logger)) {
    }

protected:
    int_type overflow(int_type ch) override {
        if (traits_type::eq_int_type(ch, traits_type::eof()))
            return ch;
        char c = traits_type::to_char_type(ch);
        _buffer += c;
        if (c == '\n') {
            _logger->info(_buffer);
            _buffer.clear();
        }
        return ch;
    }

private:
    std::shared_ptr<spdlog::logger> _logger;
    std::string                     _buffer;
};

// Activate dedicated GPU on NVIDIA laptops with both integrated and dedicated GPUs
extern "C" {
    _declspec(dllexport) DWORD NvOptimusEnablement = 0x00000001;
}

// Set Agility SDK version
extern "C" { __declspec(dllexport) extern const UINT D3D12SDKVersion = 722;}

extern "C" { __declspec(dllexport) extern const char* D3D12SDKPath = ".\\D3D\\"; }

BR_EXPORT_ENVIRONMENT_OVERRIDES()

#pragma comment(lib, "WinPixEventRuntime.lib")

namespace {
    void ResetD3D12SmokeValidationMessages() {
        auto device = br::extensions::GetRenderDevice();
        ID3D12Device* nativeDevice = rhi::dx12::get_device(device);
        Microsoft::WRL::ComPtr<ID3D12InfoQueue> infoQueue;
        if (nativeDevice && SUCCEEDED(nativeDevice->QueryInterface(IID_PPV_ARGS(&infoQueue)))) {
            infoQueue->ClearStoredMessages();
        }
    }

    bool D3D12SmokeValidationFailed() {
        auto device = br::extensions::GetRenderDevice();
        ID3D12Device* nativeDevice = rhi::dx12::get_device(device);
        Microsoft::WRL::ComPtr<ID3D12InfoQueue> infoQueue;
        if (!nativeDevice || FAILED(nativeDevice->QueryInterface(IID_PPV_ARGS(&infoQueue)))) {
            spdlog::error("Pipeline replacement smoke test could not query the D3D12 InfoQueue.");
            return true;
        }

        bool failed = false;
        UINT64 matchedCount = 0;
        UINT64 loggedCount = 0;
        const UINT64 messageCount = infoQueue->GetNumStoredMessagesAllowedByRetrievalFilter();
        for (UINT64 index = 0; index < messageCount; ++index) {
            SIZE_T messageBytes = 0;
            if (FAILED(infoQueue->GetMessage(index, nullptr, &messageBytes)) || messageBytes == 0) continue;
            std::vector<std::byte> storage(messageBytes);
            auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
            if (FAILED(infoQueue->GetMessage(index, message, &messageBytes))) continue;

            const bool isClearMismatch =
                message->ID == D3D12_MESSAGE_ID_CLEARRENDERTARGETVIEW_MISMATCHINGCLEARVALUE;
            const bool isError =
                message->Severity == D3D12_MESSAGE_SEVERITY_ERROR
                || message->Severity == D3D12_MESSAGE_SEVERITY_CORRUPTION;
            if (!isClearMismatch && !isError) continue;

            failed = true;
            ++matchedCount;
            if (loggedCount < 16) {
                ++loggedCount;
                spdlog::error(
                    "Pipeline replacement smoke D3D12 validation message: severity={} id={} {}",
                    static_cast<uint32_t>(message->Severity),
                    static_cast<uint32_t>(message->ID),
                    message->pDescription ? message->pDescription : "<no description>");
            }
        }
        if (matchedCount > loggedCount) {
            spdlog::error(
                "Pipeline replacement smoke suppressed {} additional matching D3D12 messages.",
                matchedCount - loggedCount);
        }
        return failed;
    }
}

namespace crashlog {

    inline std::terminate_handler g_prev = nullptr;

    static std::string StacktraceString() {
#if defined(__cpp_lib_stacktrace) && (__cpp_lib_stacktrace >= 202011L)
        try {
            std::ostringstream oss;
            oss << std::stacktrace::current();
            return oss.str();
        }
        catch (...) {
            return "(stacktrace capture failed)";
        }
#else
        return "(no <stacktrace> support in this build)";
#endif
    }

    [[noreturn]] void TerminateHandler() noexcept
    {
        // Best-effort logging; never let this handler throw.
        try {
            if (auto eptr = std::current_exception()) {
                try {
                    std::rethrow_exception(eptr);
                }
                catch (const std::exception& e) {
                    spdlog::critical("FATAL: uncaught exception: {}\nwhat(): {}",
                        typeid(e).name(), e.what());
                }
                catch (...) {
                    spdlog::critical("FATAL: uncaught non-std exception");
                }
            }
            else {
                spdlog::critical("FATAL: std::terminate called (no active exception)");
            }

            spdlog::critical("Stacktrace:\n{}", StacktraceString());

            // Force logs out
            spdlog::apply_all([](const std::shared_ptr<spdlog::logger>& lg) { lg->flush(); });
            spdlog::shutdown();
        }
        catch (...) {
            // ?
            __debugbreak();
        }

        std::abort();
    }

    inline void InstallTerminateHandler()
    {
        g_prev = std::set_terminate(&TerminateHandler);
    }

}

Renderer renderer;
UINT default_x_res = 3840;
UINT default_y_res = 2160;

namespace {

DWORD_PTR PickHighestAllowedProcessorMask(DWORD_PTR processMask) {
    if (processMask == 0) {
        return 0;
    }

    DWORD_PTR selectedMask = 0;
    for (DWORD_PTR candidateMask = 1; candidateMask != 0; candidateMask <<= 1) {
        if ((processMask & candidateMask) != 0) {
            selectedMask = candidateMask;
        }
    }

    return selectedMask;
}

void ConfigureMainRenderThreadScheduling() {
    DWORD_PTR processMask = 0;
    DWORD_PTR systemMask = 0;
    if (!GetProcessAffinityMask(GetCurrentProcess(), &processMask, &systemMask)) {
        spdlog::warn("Failed to query process affinity mask for main render thread: {}", GetLastError());
        return;
    }

    const DWORD_PTR renderThreadMask = PickHighestAllowedProcessorMask(processMask);
    if (renderThreadMask == 0) {
        spdlog::warn("Could not choose a processor affinity mask for the main render thread");
        return;
    }

    if (SetThreadAffinityMask(GetCurrentThread(), renderThreadMask) == 0) {
        spdlog::warn("Failed to set main render thread affinity mask {:#x}: {}", renderThreadMask, GetLastError());
    }
    else {
        spdlog::info("Pinned main render thread to affinity mask {:#x}", renderThreadMask);
    }

    if (!SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL)) {
        spdlog::warn("Failed to set main render thread priority above normal: {}", GetLastError());
    }
    else {
        spdlog::info("Set main render thread priority to above normal");
    }
}

bool IsRendererInputMessage(UINT message) {
    switch (message) {
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
    case WM_KEYUP:
    case WM_SYSKEYUP:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
    case WM_MBUTTONDOWN:
    case WM_MBUTTONUP:
    case WM_MOUSEMOVE:
    case WM_MOUSEWHEEL:
    case WM_INPUT:
        return true;
    default:
        return false;
    }
}

bool IsRendererKeyboardInputMessage(UINT message) {
    switch (message) {
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
    case WM_KEYUP:
    case WM_SYSKEYUP:
        return true;
    default:
        return false;
    }
}

bool IsRendererMouseReleaseMessage(UINT message) {
    switch (message) {
    case WM_LBUTTONUP:
    case WM_RBUTTONUP:
    case WM_MBUTTONUP:
        return true;
    default:
        return false;
    }
}

bool ShouldBlockRendererInputForImGui(UINT message) {
    if (ImGui::GetCurrentContext() == nullptr) {
        return false;
    }

    const ImGuiIO& io = ImGui::GetIO();
    if (IsRendererKeyboardInputMessage(message)) {
        return message != WM_KEYUP && message != WM_SYSKEYUP && io.WantCaptureKeyboard;
    }

    if (IsRendererMouseReleaseMessage(message)) {
        return false;
    }

    // ImGui computes this from the previous frame specifically so the host
    // application can decide where to dispatch mouse input.  Hover/active
    // queries are broader than capture intent and caused the renderer camera
    // to lose mouse input whenever the cursor happened to be over a menu.
    return io.WantCaptureMouse;
}

}


void ProcessRawInput(LPARAM lParam) {
    UINT dwSize = 0;

    // Get the size of the raw input data
    GetRawInputData((HRAWINPUT)lParam, RID_INPUT, nullptr, &dwSize, sizeof(RAWINPUTHEADER));

    // Allocate memory for the raw input data
    LPBYTE lpb = new BYTE[dwSize];
    if (lpb == nullptr) {
        return;
    }

    // Get the raw input data
    if (GetRawInputData((HRAWINPUT)lParam, RID_INPUT, lpb, &dwSize, sizeof(RAWINPUTHEADER)) != dwSize) {
        std::cerr << "GetRawInputData does not return correct size!" << std::endl;
    }

    RAWINPUT* raw = (RAWINPUT*)lpb;

    if (raw->header.dwType == RIM_TYPEKEYBOARD) {
        // Process keyboard input
        RAWKEYBOARD& rawKB = raw->data.keyboard;
        //std::cout << "Virtual key: " << rawKB.VKey << ", Scan code: " << rawKB.MakeCode << std::endl;

        // Check if the escape key is pressed
        if (rawKB.VKey == VK_ESCAPE) {
            PostQuitMessage(0); // Exit the application
        }

    }
    else if (raw->header.dwType == RIM_TYPEMOUSE) {
        // Process mouse input
        RAWMOUSE& rawMouse = raw->data.mouse;
    }

    delete[] lpb;
}

// Window callback procedure
LRESULT CALLBACK WndProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam);

// --no-input: the renderer takes no keyboard or mouse input, so the camera stays where it starts. Raw input is registered
// with RIDEV_INPUTSINK, which delivers it while other windows have focus: unattended runs (measurements, captures) would
// otherwise follow whatever the user does elsewhere.
bool g_rendererInputDisabled = false;

void RegisterRawInputDevices(HWND hwnd) {
    RAWINPUTDEVICE rid[2];

    // Register keyboard
    rid[0].usUsagePage = 0x01;
    rid[0].usUsage = 0x06;
    rid[0].dwFlags = RIDEV_INPUTSINK; // Receive input even when not in focus
    rid[0].hwndTarget = hwnd;

    // Register mouse
    rid[1].usUsagePage = 0x01;
    rid[1].usUsage = 0x02;
    rid[1].dwFlags = RIDEV_INPUTSINK; // Receive input even when not in focus
    rid[1].hwndTarget = hwnd;

    if (!RegisterRawInputDevices(rid, 2, sizeof(rid[0]))) {
        MessageBox(nullptr, L"Failed to register raw input devices", L"Error", MB_OK);
        throw std::runtime_error("Failed to register raw input devices.");
    }
}


// size: of the window, at the corner of the monitor; without one it fills the monitor.
HWND InitWindow(HINSTANCE hInstance, int nCmdShow, std::optional<SIZE> size) {
    const wchar_t CLASS_NAME[] = L"DX12WindowClass";

    WNDCLASS wc = { };

    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.lpszClassName = CLASS_NAME;

    if (!RegisterClass(&wc)) {
        MessageBox(nullptr, L"Failed to register window class", L"Error", MB_OK);
        throw std::runtime_error("Failed to register window class.");
    }

    HWND hwnd = CreateWindowEx(
        0,
        CLASS_NAME,
        L"DirectX 12 Basic Renderer",
        WS_POPUP,
        CW_USEDEFAULT, CW_USEDEFAULT, default_x_res, default_y_res,
        nullptr,
        nullptr,
        hInstance,
        nullptr
    );

    if (hwnd == nullptr) {
        MessageBox(nullptr, L"Failed to create window", L"Error", MB_OK);
        throw std::runtime_error("Failed to create window.");
    }

    HMONITOR hMon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);

    MONITORINFO mi = { sizeof(mi) };
    GetMonitorInfo(hMon, &mi);

    // mi.rcMonitor is the *entire* display area, including taskbar‐covered parts
    int monX = mi.rcMonitor.left;
    int monY = mi.rcMonitor.top;
    int monWidth = mi.rcMonitor.right - mi.rcMonitor.left;
    int monHeight = mi.rcMonitor.bottom - mi.rcMonitor.top;

    SetWindowPos(
        hwnd,
        HWND_TOP,           // or HWND_TOPMOST if you want to stay above every other window
        monX, monY,        // top-left corner of the monitor
        size ? size->cx : monWidth, size ? size->cy : monHeight,
        0
    );

    ShowWindow(hwnd, nCmdShow);
    SetForegroundWindow(hwnd);
    SetFocus(hwnd);

    if (!g_rendererInputDisabled) RegisterRawInputDevices(hwnd);

    return hwnd;
}

struct point {
	float x, y, z;
};

point randomPointInSphere(float radius) {
    static std::random_device rd;
    static std::mt19937 gen(rd());
    std::uniform_real_distribution<float> dist(-1.0f, 1.0f);

    float x, y, z, len2;
    do {
        x = dist(gen);
        y = dist(gen);
        z = dist(gen);
        len2 = x * x + y * y + z * z;
    } while (len2 > 1.0f); // Ensure the point is inside the unit sphere

    // Scale to desired radius
    x *= radius;
    y *= radius;
    z *= radius;

    return {x, y, z};
}

point getRandomPointInVolume(double xmin, double xmax, 
    double ymin, double ymax, 
    double zmin, double zmax)
{
    std::random_device rd;
    std::mt19937 gen(rd());

    std::uniform_real_distribution<float> distX(static_cast<float>(xmin), static_cast<float>(xmax));
    std::uniform_real_distribution<float> distY(static_cast<float>(ymin), static_cast<float>(ymax));
    std::uniform_real_distribution<float> distZ(static_cast<float>(zmin), static_cast<float>(zmax));

    point p;
    p.x = distX(gen);
    p.y = distY(gen);
    p.z = distZ(gen);
    return p;
}

float randomFloat(float min, float max) {
	static std::random_device rd;
	static std::mt19937 gen(rd());
	std::uniform_real_distribution<float> dist(min, max);
	return dist(gen);
}

namespace {

std::optional<std::filesystem::path> FindCommandLinePath(
    std::string_view commandLine,
    std::string_view option)
{
    const auto optionPosition = commandLine.find(option);
    if (optionPosition == std::string_view::npos) return std::nullopt;
    auto valuePosition = commandLine.find_first_not_of(" \t", optionPosition + option.size());
    if (valuePosition == std::string_view::npos) return std::nullopt;
    if (commandLine[valuePosition] == '"') {
        const auto end = commandLine.find('"', valuePosition + 1);
        if (end == std::string_view::npos) return std::nullopt;
        return std::filesystem::path(commandLine.substr(valuePosition + 1, end - valuePosition - 1));
    }
    const auto end = commandLine.find_first_of(" \t", valuePosition);
    return std::filesystem::path(commandLine.substr(valuePosition, end - valuePosition));
}

// A model file as it is, or a directory's scene caches.
std::vector<std::string> ExpandDemoModelPath(const std::string& path)
{
    std::error_code error;
    if (!std::filesystem::is_directory(path, error)) return { path };
    std::vector<std::string> manifests;
    for (const auto& manifest : br::import::FindSceneManifests(path)) manifests.push_back(manifest.string());
    if (manifests.empty()) spdlog::error("{}: the directory holds no scene cache (*.brscene.json)", path);
    return manifests;
}

// The demo's static scene: Scene Explorer's Load Model placements streamed through the
// static import runtime, which publishes their static parts into the renderer's scene the
// way SARP's LiveSceneBridge does. Each static part of a model is its own group, so a scene
// streams in node by node; models can be added while the runtime runs. Skinned parts are
// kept by the asset library for the dynamic scene. The runtime runs even with no models:
// it publishes the geometry of dynamic (scripted) renderables too.
struct DemoStaticScene {
    struct Model {
        std::string path;
        XMFLOAT4X4 world;
        // Seeds the model's group ids and is its batch key, so a model added twice places
        // two copies.
        std::uint64_t key = 0;
    };

    br::staticimport::StaticImportShared shared;
    br::staticimport::ImportedAssetLibrary assets;
    std::unique_ptr<br::staticimport::StaticImportRuntime> runtime;
    // Models whose parts are not listed yet.
    std::vector<Model> unplacedModels;
    std::uint32_t modelsAdded = 0;

    DemoStaticScene() {
        assets.SetSkinnedPartsCallback([](const std::string& key, const std::vector<br::import::RenderableAssetPart>& parts) {
            spdlog::info("Demo static scene: '{}' has {} skinned parts; they are not imported as statics", key, parts.size());
        });
    }

    ~DemoStaticScene() {
        if (runtime) runtime->Shutdown();
        runtime.reset();
        assets.Shutdown();
    }

    void AddModel(const std::string& path, FXMMATRIX world) {
        Model model{ path };
        XMStoreFloat4x4(&model.world, world);
        model.key = br::staticimport::recipe::HashString(std::to_string(++modelsAdded),
            br::staticimport::recipe::HashString("br-demo-model"));
        (void)assets.TryGetLoadedParts(path);
        unplacedModels.push_back(std::move(model));
    }

    // Adds a group per static part of every model whose parts are listed.
    void PlaceLoadedModels() {
        std::erase_if(unplacedModels, [&](const Model& model) {
            const auto parts = assets.TryGetLoadedParts(model.path);
            if (!parts) return false;
            std::vector<br::staticimport::StaticImportGroup> groups;
            groups.reserve(parts->size());
            for (const auto& part : *parts) {
                if (part.skinned) continue;
                auto& group = groups.emplace_back();
                group.assetKey = br::staticimport::ImportedAssetLibrary::MakePartAssetKey(model.path, part.index);
                group.groupID = br::staticimport::recipe::HashString(group.assetKey, model.key);
                group.batchKey = model.key;
                group.name = part.name.empty() ? std::filesystem::path(model.path).filename().string() : part.name;
                // A part instanced within its file (EXT_mesh_gpu_instancing) is one group of all its placements.
                if (part.instanceMatrices.empty()) {
                    XMStoreFloat4x4(&group.instanceWorldMatrices.emplace_back(),
                        XMLoadFloat4x4(&part.localMatrix) * XMLoadFloat4x4(&model.world));
                }
                group.instanceWorldMatrices.reserve(part.instanceMatrices.size());
                for (const auto& instance : part.instanceMatrices) {
                    XMStoreFloat4x4(&group.instanceWorldMatrices.emplace_back(),
                        XMLoadFloat4x4(&instance) * XMLoadFloat4x4(&model.world));
                }
            }
            spdlog::info("Demo static scene: '{}' placed {} of {} parts", model.path, groups.size(), parts->size());
            runtime->AddOrUpdateGroups(std::move(groups));
            return true;
        });
    }

    void Start(Renderer& renderer) {
        runtime = std::make_unique<br::staticimport::StaticImportRuntime>(
            shared, br::staticimport::StaticImportSettings{}, assets,
            br::staticimport::StaticImportRuntime::Hooks{});
        runtime->AttachServices(renderer.GetSceneIngestionServices().StaticScene());
    }

    void Tick(Renderer& renderer, unsigned int frameIndex) {
        if (!runtime) Start(renderer);
        PlaceLoadedModels();
        runtime->Tick();
        if (frameIndex % 100 == 0) {
            const auto stats = runtime->GetStatsSnapshot();
            spdlog::info("Demo static scene: frame={} live_static_objects={} applied_placements={} groups_imported={} pending_groups={}",
                frameIndex, runtime->LiveStaticObjectCount(),
                runtime->Counters().lastStaticAppliedPlacements, runtime->Counters().staticDirectGroupsImported,
                stats.pendingGroups);
            spdlog::info("Demo static scene: waiting(assets={} variants={} templates={} shader_variants={}) queued(templates={} shader_variants={} ready={}) dropped(unsupported={} stale={}) acks(published={} requeued={} dropped={})",
                stats.groupsWaitingAssets, stats.groupsWaitingVariants, stats.groupsWaitingTemplates, stats.groupsWaitingShaderVariants,
                stats.templateRequestsQueued, stats.shaderVariantRequestsQueued, stats.readyGroupsQueued,
                stats.unsupportedGroupsDropped, stats.staleGroupsDropped,
                stats.groupsAckPublished, stats.groupsAckRequeued, stats.groupsAckDropped);
            for (const auto& diagnostic : stats.pendingGroupDiagnostics) spdlog::info("Demo static scene: pending {}", diagnostic);
        }
    }
};

std::optional<std::string> FindCommandLineValue(std::string_view commandLine, std::string_view option)
{
    const auto path = FindCommandLinePath(commandLine, option);
    return path ? std::optional<std::string>(path->string()) : std::nullopt;
}

// Where an option appears as a whole token: "--script" does not match inside "--script-exit". npos when absent.
size_t FindCommandLineOption(std::string_view commandLine, std::string_view option)
{
    for (size_t at = commandLine.find(option); at != std::string_view::npos; at = commandLine.find(option, at + 1)) {
        const bool startsToken = at == 0 || commandLine[at - 1] == ' ' || commandLine[at - 1] == '\t';
        const size_t end = at + option.size();
        const bool endsToken = end == commandLine.size() || commandLine[end] == ' ' || commandLine[end] == '\t';
        if (startsToken && endsToken) return at;
    }
    return std::string_view::npos;
}

bool HasCommandLineOption(std::string_view commandLine, std::string_view option)
{
    return FindCommandLineOption(commandLine, option) != std::string_view::npos;
}

// The value after a whole-token option ("--script <path>"), quoted or not.
std::optional<std::string> FindCommandLineOptionValue(std::string_view commandLine, std::string_view option)
{
    const size_t at = FindCommandLineOption(commandLine, option);
    if (at == std::string_view::npos) return std::nullopt;
    return FindCommandLineValue(commandLine.substr(at), option);
}

#if BASICRENDERER_HAS_SCRIPTING
// F5 in the demo window: run the last scenario again from its (re-read) sources.
std::atomic<bool> g_scriptReloadRequested{ false };

// D3D12 validation messages fail a running scenario. Only with the debug layer (an InfoQueue); the full check runs only
// when new messages have arrived.
std::optional<std::string> ProbeD3D12Validation(UINT64& seenMessages)
{
    auto device = br::extensions::GetRenderDevice();
    ID3D12Device* nativeDevice = rhi::dx12::get_device(device);
    Microsoft::WRL::ComPtr<ID3D12InfoQueue> infoQueue;
    if (!nativeDevice || FAILED(nativeDevice->QueryInterface(IID_PPV_ARGS(&infoQueue)))) return std::nullopt;
    const UINT64 count = infoQueue->GetNumStoredMessagesAllowedByRetrievalFilter();
    if (count == seenMessages) return std::nullopt;
    seenMessages = count;
    if (D3D12SmokeValidationFailed()) return std::string("D3D12 validation errors during the scenario (see the log)");
    return std::nullopt;
}

// C# scenarios (Scripting/, docs/scripting.md).
//   --script <file.cs|dir> [--scenario <name>] [--script-fixed-dt <seconds>] [--script-result <path>] [--script-exit]
// With --script-exit the demo quits when the scenario ends: exit code 0 passed, 1 failed, 2 compile error, 3 the
// scripting runtime could not start. The control pipe gets script.run, script.reload, script.stop and script.status,
// and F5 reruns the last scenario.
class DemoScriptRun {
public:
    std::optional<double> FixedDeltaSeconds() const { return m_fixedDelta; }
    std::optional<int> ExitCode() const { return m_exitCode; }
    // A scenario ran: the camera pose it left is not the user's to remember.
    bool RanScenario() const { return m_ranScenario; }

    void Start(std::string_view commandLine, HWND hwnd, Renderer& renderer, br::diagnostics::ControlCommandRegistry& commands, bool controlPipe)
    {
        m_hwnd = hwnd;
        // The menu runs on the host thread. Start .NET on demand when no command-line scenario or pipe needs it.
        SettingsManager::GetInstance().getSettingSetter<std::function<void(const std::string&)>>("loadScript")(
            [this, &renderer, &commands](const std::string& path) {
                std::string error;
                if (!InitializeHost(renderer, commands, error) || !Run(path, {}, {}, error)) {
                    spdlog::error("Load Script '{}': {}", path, error);
                    return;
                }
                spdlog::info("Load Script '{}': started", path);
            });
        const auto source = FindCommandLineOptionValue(commandLine, "--script");
        // Without --script, the runtime still starts when there is a control pipe, so script.run can use it.
        if (!source && !controlPipe) return;
        m_exitWhenDone = source && HasCommandLineOption(commandLine, "--script-exit");
        if (const auto result = FindCommandLineOptionValue(commandLine, "--script-result")) m_resultPath = *result;
        if (const auto dt = FindCommandLineOptionValue(commandLine, "--script-fixed-dt")) {
            m_fixedDelta = std::stod(*dt);
            if (!(*m_fixedDelta > 0.0)) m_fixedDelta.reset();
        }

        std::string error;
        if (!InitializeHost(renderer, commands, error)) {
            spdlog::error("scripting runtime: {}", error);
            Finish(3);
            return;
        }
        if (!source) return;
        const auto scenario = FindCommandLineOptionValue(commandLine, "--scenario").value_or("");
        if (!Run(*source, scenario, {}, error)) {
            spdlog::error("--script {}: {}", *source, error);
            Finish(3);
            return;
        }
        spdlog::info("--script {}: started{}{}", *source, scenario.empty() ? "" : " scenario " + scenario,
            m_fixedDelta ? std::format(", fixed time step {} s", *m_fixedDelta) : std::string());
    }

    // Before renderer.Update, with the time step the renderer will also be given.
    void Tick(uint64_t frameIndex, double deltaSeconds)
    {
        if (!m_host) return;
        if (g_scriptReloadRequested.exchange(false)) {
            std::string error;
            if (m_host->Reload(error)) {
                m_reported = false;
                spdlog::info("script: reloading {}", m_host->SourcePath().string());
            } else {
                spdlog::warn("script: F5 reload: {}", error);
            }
        }
        m_host->Tick(frameIndex, deltaSeconds);
        const auto state = m_host->State();
        if (const auto requested = m_host->RequestedExitCode(); requested && !m_exitCode) {
            WriteResult(state);
            m_exitCode = *requested;
            PostMessage(m_hwnd, WM_CLOSE, 0, 0);
            return;
        }
        if (!br::scripting::IsTerminal(state) || m_reported) return;
        m_reported = true;
        WriteResult(state);
        spdlog::info("script: scenario {}", br::scripting::ToString(state));
        if (m_exitWhenDone) Finish(br::scripting::ScriptHost::ExitCodeFor(state));
    }

    // Before the renderer shuts down: the backend lets go of the scene first.
    void Shutdown()
    {
        SettingsManager::GetInstance().getSettingSetter<std::function<void(const std::string&)>>("loadScript")({});
        if (m_host) br::diagnostics::SetExternalUiPanel({});
        m_host.reset();
    }

private:
    bool InitializeHost(Renderer& renderer, br::diagnostics::ControlCommandRegistry& commands, std::string& error)
    {
        if (m_host) return true;
        br::scripting::ScriptHostOptions options;
        options.logSink = [](br::scripting::LogLevel level, std::string_view line) {
            spdlog::log(static_cast<spdlog::level::level_enum>(static_cast<int>(level)), "[script] {}", line);
        };
        br::scripting::RendererScriptBackendOptions backend;
        backend.renderer = &renderer;
        backend.commands = &commands;
        options.backend = br::scripting::CreateRendererScriptBackend(backend);
        options.failureProbe = [seen = UINT64(0)]() mutable { return ProbeD3D12Validation(seen); };
        // Scenarios draw menus (ctx.Gui) into the renderer's ImGui frame, from its external panel slot.
        options.extensions = [](std::string_view name, uint32_t version) -> const void* {
            return name == BR_SCRIPT_GUI_EXTENSION && version <= BR_SCRIPT_GUI_VERSION ? &br::scripting::ImGuiScriptGuiTable() : nullptr;
        };
        m_host = br::scripting::ScriptHost::Create(std::move(options), error);
        if (!m_host) return false;
        br::diagnostics::SetExternalUiPanel([this] { m_host->DrawGui(); }, false);
        RegisterCommands(commands);
        return true;
    }

    bool Run(const std::filesystem::path& source, std::string_view scenario, std::string_view options, std::string& error)
    {
        if (br::scripting::IsBusy(m_host->State())) m_host->Stop("replaced by a new script");
        if (!m_host->RunScenario(source, scenario, error, options)) return false;
        m_reported = false;
        m_ranScenario = true;
        return true;
    }

    void RegisterCommands(br::diagnostics::ControlCommandRegistry& commands)
    {
        // script.run {path, scenario?, timeout_seconds?}: compiles and runs a scenario (stopping one still running).
        commands.Register("script.run", [this](const br::diagnostics::ControlRequest& request) {
            const auto path = request.args.at("path").get<std::string>();
            const auto scenario = request.args.value("scenario", "");
            nlohmann::json options = nlohmann::json::object();
            if (request.args.contains("timeout_seconds")) options["timeout_seconds"] = request.args.at("timeout_seconds");
            std::string error;
            if (!Run(path, scenario, options.empty() ? std::string() : options.dump(), error)) throw std::runtime_error(error);
            return Describe();
        });
        commands.Register("script.reload", [this](const br::diagnostics::ControlRequest&) {
            std::string error;
            if (!m_host->Reload(error)) throw std::runtime_error(error);
            m_reported = false;
            return Describe();
        });
        commands.Register("script.stop", [this](const br::diagnostics::ControlRequest& request) {
            m_host->Stop(request.args.value("reason", "stopped by script.stop"));
            return Describe();
        });
        // script.status: state (idle, compiling, running, passed, failed, compile_error), source, scenario, and the
        // last result document.
        commands.Register("script.status", [this](const br::diagnostics::ControlRequest&) { return Describe(); });
    }

    nlohmann::json Describe() const
    {
        nlohmann::json reply = {
            { "state", br::scripting::ToString(m_host->State()) },
            { "source", m_host->SourcePath().string() },
            { "scenario", m_host->ScenarioName() },
        };
        if (!m_host->ResultJson().empty()) reply["result"] = nlohmann::json::parse(m_host->ResultJson(), nullptr, false);
        return reply;
    }

    void WriteResult(br::scripting::ScenarioState state)
    {
        if (!m_resultPath) return;
        std::error_code ec;
        if (m_resultPath->has_parent_path()) std::filesystem::create_directories(m_resultPath->parent_path(), ec);
        std::ofstream out(*m_resultPath, std::ios::binary | std::ios::trunc);
        out << (m_host ? m_host->ResultJson() : std::string("{}"));
        if (!out) spdlog::error("--script-result: could not write {}", m_resultPath->string());
        else spdlog::info("--script-result: {} ({})", m_resultPath->string(), br::scripting::ToString(state));
    }

    // Without --script-exit the demo keeps running after the scenario ends.
    void Finish(int exitCode)
    {
        if (!m_exitWhenDone) return;
        m_exitCode = exitCode;
        PostMessage(m_hwnd, WM_CLOSE, 0, 0);
    }

    std::unique_ptr<br::scripting::ScriptHost> m_host;
    std::optional<std::filesystem::path> m_resultPath;
    std::optional<double> m_fixedDelta;
    std::optional<int> m_exitCode;
    HWND m_hwnd = nullptr;
    bool m_exitWhenDone = false;
    bool m_reported = false;
    bool m_ranScenario = false;
};
#endif

br::telemetry::sampling::ReadinessSnapshot BuildDemoSamplingReadiness(const Renderer& renderer)
{
    const auto source = renderer.GetSamplingReadinessSnapshot();
    br::telemetry::sampling::ReadinessSnapshot result;
    result.values = {
        { "scene_task_in_flight", source.sceneTaskInFlight ? 1 : 0 },
        { "pending_texture_reloads", source.pendingTextureReloads },
        { "full_resolution_textures", source.fullResolutionTextures },
        { "resident_clod_groups", source.residentClodGroups },
        { "queued_clod_requests", source.queuedClodRequests },
        { "in_flight_clod_groups", source.inFlightClodGroups },
        { "completed_clod_results", source.completedClodResults },
        { "pending_direct_storage_launches", source.pendingDirectStorageLaunches },
        { "pending_direct_storage_uploads", source.pendingDirectStorageUploads },
        { "io_tasks", source.ioTasks },
        { "background_tasks", source.backgroundTasks },
        { "shader_compile_tasks", source.shaderCompileTasks },
        { "deferred_retire_queue", static_cast<std::int64_t>(source.deferredRetireQueueDepth) },
        { "draw_records_allocated", static_cast<std::int64_t>(source.drawRecordsAllocated) }
    };
    return result;
}

std::string DemoSamplingSignature(const br::telemetry::sampling::ReadinessSnapshot& snapshot)
{
    std::ostringstream output;
    for (const char* key : {
        "full_resolution_textures", "resident_clod_groups", "draw_records_allocated" }) {
        if (const auto found = snapshot.values.find(key); found != snapshot.values.end()) {
            output << key << '=' << found->second << ';';
        }
    }
    return output.str();
}

namespace {

// capture.hdr: one frame's radiance as an RGBA32F DDS, from the path tracer's accumulation buffer or the HDR colour that
// tonemapping reads. Like pso.recompile it answers with a job id; job.status reports it.
class DemoHdrCaptures {
public:
    // Apart from the pipeline jobs' ids, so job.status can tell them apart.
    static constexpr std::uint64_t kFirstJobId = 1ull << 48;

    std::uint64_t Request(Renderer& renderer, const nlohmann::json& document)
    {
        const auto& pathField = document.at("path");
        if (!pathField.is_string() || pathField.get_ref<const std::string&>().empty()) {
            throw std::runtime_error("capture.hdr 'path' must be a non-empty string");
        }
        const auto accumulation = renderer.GetPathTracingAccumulation();
        const std::string target = document.value("target", accumulation.buffer ? std::string("accumulation") : std::string("hdr"));
        // stochastic_diffuse / stochastic_specular: stochastic lighting's output (docs/stochastic_lighting.md), as the deferred
        // pass reads it, at render resolution. stochastic_guide: the denoiser's guide (docs/stochastic_lighting.md "Guide-normalized accumulation"; r the demodulated unshadowed diffuse luminance, g the specular; written only while stochasticLightingNormalize
        // is on).
        const auto checkTarget = [](const std::string& name) {
            // raw:<resource>[@<pass>]: any graph texture's bytes as they are (tight rows, no conversion) plus a .json sidecar
            // with width, height, format and bytes per pixel, read after <pass> (default DeferredShadingPass), or before it with
            // @before:<pass>. For exact A/B checks.
            // hdr_pre_upscale: the HDR colour as the upscaler reads it (render resolution, before its history), as a raw read
            // named hdr_pre_upscale. A launch's upscaled image follows the upscaler's history; this one does not.
            if (name.rfind("raw:", 0) == 0 && name.size() > 4u) return;
            if (name != "accumulation" && name != "hdr" && name != "hdr_pre_upscale" && name != "stochastic_diffuse" && name != "stochastic_specular"
                && name != "stochastic_guide") {
                throw std::runtime_error("capture.hdr 'target' must be 'accumulation', 'hdr', 'hdr_pre_upscale', 'surface', 'stochastic_diffuse', 'stochastic_specular', 'stochastic_guide' or 'raw:<resource>'");
            }
        };
        // "targets": several targets read in the same frame, and "frames": that many consecutive frames. The path then names
        // each file with the placeholders {target} (needed with more than one target) and {frame} (1-based; needed with more
        // than one frame). "luminance": true writes one R32F channel, the Rec. 709 luminance, instead of RGBA32F.
        // "surface" stands for the material-facing canonical surface targets as raw reads (docs/material/Slab_Implementation_Plan.md
        // P0.2); scripts/material_image_compare.py reads them through their sidecars.
        std::vector<std::string> targets;
        const auto addTarget = [&targets](const std::string& name) {
            if (name != "surface") {
                targets.push_back(name);
                return;
            }
            for (const std::string_view id : { Builtin::Surface::BaseColorOpacity, Builtin::Surface::NormalRoughness, Builtin::Surface::SpecularAo,
                     Builtin::Surface::Emissive, Builtin::Surface::SlabHeader, Builtin::Surface::RecordOffset,
                     // Which pixels a writer covered (slab_storage_decode.py: every one has a header, P5b.3): the identity every
                     // surface writer writes, and the linear depth the deferred pass lights wherever it is not the far value.
                     Builtin::Surface::Identity, Builtin::PrimaryCamera::LinearDepthMap }) {
                targets.push_back("raw:" + std::string(id));
            }
        };
        if (document.contains("targets")) {
            for (const auto& entry : document.at("targets")) addTarget(entry.get<std::string>());
            if (targets.empty()) throw std::runtime_error("capture.hdr 'targets' must not be empty");
        } else {
            addTarget(target);
        }
        for (const auto& name : targets) checkTarget(name);
        const std::uint32_t frames = document.value("frames", std::uint32_t{ 1 });
        if (frames == 0u || frames > 256u) throw std::runtime_error("capture.hdr 'frames' must be 1 to 256");
        // "average": true writes each target once, the mean of its frames, as RGBA32F (raw targets too: a float format is
        // converted, any other refused). For a per-frame noise the frames' mean removes, in deterministic mode.
        const bool average = document.value("average", false);
        if (average && std::ranges::any_of(targets, [](const std::string& name) { return name == "accumulation"; })) {
            throw std::runtime_error("capture.hdr: 'average' does not take the accumulation target");
        }
        const std::string pathPattern = pathField.get<std::string>();
        if (targets.size() > 1u && pathPattern.find("{target}") == std::string::npos) {
            throw std::runtime_error("capture.hdr: a path for several targets needs {target}");
        }
        if (frames > 1u && !average && pathPattern.find("{frame}") == std::string::npos) {
            throw std::runtime_error("capture.hdr: a path for several frames needs {frame}");
        }
        const bool multiple = targets.size() > 1u || frames > 1u;
        if (multiple && std::ranges::find(targets, std::string("accumulation")) != targets.end()) {
            throw std::runtime_error("capture.hdr: the accumulation target takes one frame on its own");
        }
        const std::uint64_t spp = document.value("spp", std::uint64_t{ 0 });
        if ((targets.front() == "accumulation" || spp > 0u) && !accumulation.buffer) {
            throw std::runtime_error("path tracing is not accumulating: set enablePathTracing and pathTracingAccumulate first");
        }
        const double timeoutSeconds = document.value("timeout_seconds", 300.0);
        if (!(timeoutSeconds > 0.0)) throw std::runtime_error("capture.hdr 'timeout_seconds' must be positive");
        // "at_frame": N reads the frame the renderer counts as its Nth (the sidecar's frames_rendered_at_request counts the same
        // way), so two launches capture the same jitter phase and the same per-frame noise seeds (docs/determinism.md). A
        // request that arrives after that frame fails rather than capture another one.
        const std::uint64_t atFrame = document.value("at_frame", std::uint64_t{ 0 });
        if (atFrame != 0u && renderer.GetTotalFramesRendered() > atFrame) {
            throw std::runtime_error("capture.hdr 'at_frame' " + std::to_string(atFrame) + " has passed (frame " +
                std::to_string(renderer.GetTotalFramesRendered()) + ")");
        }

        auto job = std::make_shared<Job>();
        job->id = m_nextId++;
        job->path = std::filesystem::absolute(std::filesystem::path(pathPattern));
        job->accumulation = targets.front() == "accumulation";
        job->target = targets.front();
        job->targets = targets;
        job->frames = frames;
        job->average = average;
        job->luminance = document.value("luminance", false);
        job->spp = spp;
        job->atFrame = atFrame;
        job->deadline = std::chrono::steady_clock::now()
            + std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(timeoutSeconds));
        if (job->path.has_parent_path()) std::filesystem::create_directories(job->path.parent_path());
        WriteSidecar(renderer, *job, document);
        std::scoped_lock lock(m_mutex);
        m_jobs.emplace(job->id, job);
        return job->id;
    }

    std::optional<nlohmann::json> Status(std::uint64_t id)
    {
        std::shared_ptr<Job> job;
        {
            std::scoped_lock lock(m_mutex);
            const auto found = m_jobs.find(id);
            if (found == m_jobs.end()) return std::nullopt;
            job = found->second;
        }
        std::scoped_lock lock(job->mutex);
        return nlohmann::json{
            { "id", job->id }, { "kind", "capture.hdr" }, { "state", StateName(job->state) }, { "error", job->error },
            { "path", job->path.string() }, { "target", job->target }, { "targets", job->targets },
            { "frames", job->frames }, { "frames_issued", job->issuedFrames }, { "files_written", job->written },
            { "spp_requested", job->spp }, { "width", job->width }, { "height", job->height },
            { "samples_min", job->samplesMin }, { "samples_max", job->samplesMax }, { "reads", job->reads },
            { "frames_since_restart", job->framesSinceRestart }, { "at_frame", job->atFrame },
        };
    }

    // Each frame, on the thread that renders: starts the readbacks of the jobs whose samples are in, and expires the rest.
    void Pump(Renderer& renderer)
    {
        std::vector<std::shared_ptr<Job>> jobs;
        {
            std::scoped_lock lock(m_mutex);
            for (const auto& [id, job] : m_jobs) jobs.push_back(job);
        }
        const auto now = std::chrono::steady_clock::now();
        for (const auto& job : jobs) {
            std::scoped_lock lock(job->mutex);
            if (job->state == State::Published || job->state == State::Failed) continue;
            if (now >= job->deadline) {
                if (job->state == State::Reading || job->outstanding > 0u) Fail(*job, "timed out waiting for the readback");
                else if (job->atFrame != 0u && renderer.GetTotalFramesRendered() < job->atFrame)
                    Fail(*job, "timed out waiting for frame " + std::to_string(job->atFrame) + " (at frame " +
                        std::to_string(renderer.GetTotalFramesRendered()) + ")");
                else Fail(*job, "timed out with " + std::to_string(job->framesSinceRestart) + " of " + std::to_string(job->spp) + " samples");
                continue;
            }
            if (job->state != State::Waiting) continue;
            // The next frame's reads wait until a frame has taken the last raw ones: a new raw read waits for the graph that has its
            // copy pass, and whatever is requested meanwhile would copy that graph's first frame again.
            if (std::ranges::any_of(job->lastReads, [](const br::ReadbackCaptureTaken& taken) { return taken && !*taken; })) continue;
            if (job->atFrame != 0u) {
                const auto rendered = renderer.GetTotalFramesRendered();
                if (rendered < job->atFrame) continue;
                if (rendered > job->atFrame && job->issuedFrames == 0u) {
                    Fail(*job, "frame " + std::to_string(job->atFrame) + " passed before the capture could read it (frame " +
                        std::to_string(rendered) + ")");
                    continue;
                }
            }
            try {
                StartRead(renderer, job);
            } catch (const std::exception& exception) {
                Fail(*job, exception.what());
            }
        }
    }

private:
    enum class State { Waiting, Reading, Published, Failed };

    struct Job {
        std::mutex mutex;
        std::uint64_t id = 0;
        std::filesystem::path path;
        bool accumulation = true;
        std::string target;
        // Several targets over consecutive frames (not the accumulation): each frame's readbacks are requested on its own
        // frame, so the frames are consecutive unless one passes without a graph. They count from the first frame that copies.
        std::vector<std::string> targets;
        std::uint32_t frames = 1, issuedFrames = 0, outstanding = 0, written = 0;
        std::vector<br::ReadbackCaptureTaken> lastReads; // the last issued frame's raw reads
        // "average": each target's frames summed (RGBA32F) by its output path, written once all of them are in.
        bool average = false;
        struct Sum { std::vector<float> rgba; std::uint32_t frames = 0; std::uint32_t width = 0, height = 0; };
        std::map<std::filesystem::path, Sum> sums;
        bool luminance = false;
        std::uint64_t spp = 0;
        std::uint64_t atFrame = 0;  // 0: the next frame
        std::chrono::steady_clock::time_point deadline;
        State state = State::Waiting;
        std::string error;
        std::uint32_t width = 0, height = 0;
        float samplesMin = 0.0f, samplesMax = 0.0f;
        std::uint64_t framesSinceRestart = 0;
        std::uint32_t reads = 0;
    };

    static const char* StateName(State state)
    {
        switch (state) {
        case State::Waiting: return "waiting";
        case State::Reading: return "reading";
        case State::Published: return "published";
        case State::Failed: return "failed";
        }
        return "unknown";
    }

    static void Fail(Job& job, std::string error)
    {
        job.state = State::Failed;
        job.error = std::move(error);
        spdlog::error("capture.hdr {} '{}': {}", job.id, job.path.string(), job.error);
    }

    // Called with job->mutex held.
    static void StartRead(Renderer& renderer, const std::shared_ptr<Job>& job)
    {
        auto* graph = renderer.GetRenderGraph();
        if (!graph) return; // Between graphs; try next frame.
        auto* readbacks = br::GetReadbackCaptureService();
        if (!readbacks) throw std::runtime_error("the render graph has no readback service");
        const auto accumulation = renderer.GetPathTracingAccumulation();
        job->framesSinceRestart = accumulation.framesSinceRestart;
        if (job->accumulation || job->spp > 0u) {
            // A graph rebuild (an accumulation toggle) has no buffer until it is built.
            if (!accumulation.buffer || accumulation.framesSinceRestart < job->spp) return;
        }
        ++job->reads;
        if (job->accumulation) {
            auto callback = [job](br::ReadbackCaptureResult&& result) {
                OffDeliveryThread([job, result = std::move(result)]() mutable { OnRead(job, std::move(result)); });
            };
            job->state = State::Reading;
            // Not aliased (it is the history), so it can be read after the whole graph without interrupting it.
            readbacks->RequestReadbackCaptureAfterGraph(accumulation.buffer.get(), org::RangeSpec{}, std::move(callback));
            return;
        }
        // Resolve every target before requesting any, so a frame is read whole or not at all.
        struct Read { std::shared_ptr<org::Resource> resource; std::string anchor; std::string target; bool raw = false; std::string identifier; };
        std::vector<Read> reads;
        for (const auto& target : job->targets) {
            if (target.rfind("raw:", 0) == 0) {
                std::string name = target.substr(4);
                std::string anchor = "DeferredShadingPass";
                if (const auto at = name.find('@'); at != std::string::npos) {
                    anchor = name.substr(at + 1);
                    name.resize(at);
                }
                auto texture = graph->RequestCurrentResource(org::ResourceIdentifier{ name }, true);
                if (!texture) throw std::runtime_error("the render graph has no resource " + name);
                reads.push_back({ std::move(texture), std::move(anchor), target, true, std::move(name) });
                continue;
            }
            if (target == "stochastic_diffuse" || target == "stochastic_specular") {
                const org::ResourceIdentifier id{ target == "stochastic_diffuse"
                    ? Builtin::StochasticLighting::Diffuse : Builtin::StochasticLighting::Specular };
                auto texture = graph->RequestCurrentResource(id, true);
                if (!texture) throw std::runtime_error("stochastic lighting is not running (no " + target + " texture)");
                reads.push_back({ std::move(texture), "DeferredShadingPass", target });
                continue;
            }
            if (target == "stochastic_guide") {
                // org::stochasticdi::res::Guide, registered by the stochastic lighting module with the denoiser in its (the Shading
                // epoch's) graph.
                auto* shading = renderer.GetFrameEpochRenderGraph(br::render::kShadingEpoch);
                auto texture = shading ? shading->RequestCurrentResource(org::ResourceIdentifier{ "Stochastic::Guide" }, true) : nullptr;
                if (!texture) throw std::runtime_error("stochastic lighting's denoiser is not running (no guide texture)");
                reads.push_back({ std::move(texture), "DeferredShadingPass", target });
                continue;
            }
            if (target == "hdr_pre_upscale") {
                constexpr const char* kUpscaler = "UpscalingPass";
                if (const auto* statistics = graph->GetStatisticsService()) {
                    const auto passIndices = statistics->PassIndices();
                    const auto& names = passIndices->names;
                    if (!names.empty() && std::ranges::find(names, std::string(kUpscaler)) == names.end()) {
                        throw std::runtime_error("the render graph has no UpscalingPass to read its input at");
                    }
                }
                std::string name{ Builtin::Color::HDRColorTarget };
                auto texture = graph->RequestCurrentResource(org::ResourceIdentifier{ name }, true);
                if (!texture) throw std::runtime_error("the render graph has no " + name);
                reads.push_back({ std::move(texture), std::string(br::kReadbackBeforePrefix) + kUpscaler, target, true, std::move(name) });
                continue;
            }
            // The upscaled HDR colour aliases, so it is read where tonemapping reads it, after the upscaler's write: output
            // resolution, without bloom (tonemapping adds that).
            constexpr const char* kAnchor = "TonemappingPass";
            if (const auto* statistics = graph->GetStatisticsService()) {
                const auto passIndices = statistics->PassIndices();  // a copy: builds register passes on the build thread
                const auto& names = passIndices->names;
                if (!names.empty() && std::ranges::find(names, std::string(kAnchor)) == names.end()) {
                    throw std::runtime_error("the render graph has no TonemappingPass to read the HDR colour at");
                }
            }
            auto hdr = graph->RequestCurrentResource(org::ResourceIdentifier{ Builtin::PostProcessing::UpscaledHDR }, true);
            if (!hdr) throw std::runtime_error("the render graph has no Builtin::PostProcessing::UpscaledHDR");
            reads.push_back({ std::move(hdr), kAnchor, target });
        }
        const std::uint32_t frame = ++job->issuedFrames;
        job->lastReads.clear();
        for (auto& read : reads) {
            ++job->outstanding;
            std::string fileTarget = read.target;
            if (read.raw) std::ranges::replace_if(fileTarget, [](char c) { return c == ':' || c == '@' || c == '/' || c == '\\'; }, '_');
            auto path = FilePath(*job, fileTarget, frame);
            auto callback = [job, path = std::move(path), raw = read.raw](br::ReadbackCaptureResult&& result) {
                OffDeliveryThread([job, path, raw, result = std::move(result)]() mutable {
                    if (job->average) AccumulateAverage(job, path, std::move(result));
                    else if (raw) OnRawRead(job, path, std::move(result));
                    else OnFrameRead(job, path, std::move(result));
                });
            };
            if (read.raw) {
                // By identifier: the copy pass finds the resource in the graph it is built into.
                job->lastReads.push_back(readbacks->RequestGraphResourceCapture(read.anchor, read.identifier, org::RangeSpec{}, std::move(callback)));
            } else {
                readbacks->RequestReadbackCapture(read.anchor, read.resource.get(), org::RangeSpec{}, std::move(callback));
            }
        }
        // Waiting until the last frame's readbacks are requested, so Pump calls this again next frame.
        if (job->issuedFrames == job->frames) job->state = State::Reading;
    }

    // <path>.capture.json beside the capture (placeholders read "all"): what the frame was rendered with, so a baseline can be
    // reproduced and two captures can be checked for comparability (docs/material/Slab_Implementation_Plan.md P0.2). The state
    // is the request's; the capture's frames follow it. "meta" in the request (scenario, repository revisions, GPU and driver,
    // which the caller knows best) is copied through.
    static void WriteSidecar(Renderer& renderer, const Job& job, const nlohmann::json& request)
    {
        nlohmann::json sidecar{
            { "job_id", job.id }, { "targets", job.targets }, { "frames", job.frames }, { "spp", job.spp },
            { "luminance", job.luminance }, { "average", job.average }, { "frames_rendered_at_request", renderer.GetTotalFramesRendered() },
            { "path_tracing_frames_since_restart", renderer.GetPathTracingAccumulation().framesSinceRestart },
        };
        if (const auto meta = request.find("meta"); meta != request.end()) sidecar["meta"] = *meta;
        if (auto& scene = renderer.GetCurrentScene(); scene && scene->HasUsablePrimaryCamera()) {
            DirectX::XMFLOAT3 position;
            DirectX::XMFLOAT4 rotation;
            auto camera = scene->GetPrimaryCamera();
            DirectX::XMStoreFloat3(&position, camera.get<Components::Position>().pos);
            DirectX::XMStoreFloat4(&rotation, DirectX::XMQuaternionNormalize(camera.get<Components::Rotation>().rot));
            nlohmann::json pose{ { "position", { position.x, position.y, position.z } }, { "rotation", { rotation.x, rotation.y, rotation.z, rotation.w } } };
            if (const auto* projection = camera.try_get<Components::Camera>()) {
                pose["fov_deg"] = projection->fov * (180.0f / DirectX::XM_PI);
                pose["aspect"] = projection->aspect;
                pose["z_near"] = projection->zNear;
                pose["z_far"] = projection->zFar;
            }
            sidecar["camera"] = std::move(pose);
        }
        nlohmann::json settings = nlohmann::json::object();
        for (const auto& name : br::extensions::ListSettingNames()) {
            try {
                settings[name] = br::diagnostics::SettingValueToJson(br::extensions::ReadSettingValue(name));
            } catch (const std::exception&) {
                // Callback settings have no value.
            }
        }
        sidecar["settings"] = std::move(settings);
        std::string path = job.path.string();
        for (const std::string key : { "{target}", "{frame}" }) {
            for (auto at = path.find(key); at != std::string::npos; at = path.find(key)) path.replace(at, key.size(), "all");
        }
        std::ofstream(path + ".capture.json") << sidecar.dump(2) << '\n';
    }

    static std::filesystem::path FilePath(const Job& job, const std::string& target, std::uint32_t frame)
    {
        std::string path = job.path.string();
        const auto replace = [&path](const std::string& key, const std::string& value) {
            for (auto at = path.find(key); at != std::string::npos; at = path.find(key, at + value.size())) path.replace(at, key.size(), value);
        };
        replace("{target}", target);
        // An averaged capture writes one file per target, its frames' mean: {frame} reads "mean".
        replace("{frame}", job.average ? std::string("mean") : std::to_string(frame));
        return path;
    }

    static void OnFrameRead(const std::shared_ptr<Job>& job, const std::filesystem::path& path, br::ReadbackCaptureResult&& result)
    {
        // Converted and written outside the job's lock: the render thread takes it every frame (Pump).
        {
            std::scoped_lock lock(job->mutex);
            if (job->state == State::Failed || job->state == State::Published) return;
        }
        std::string error;
        try {
            std::vector<float> pixels = ToRgba32F(result);
            if (job->luminance) {
                for (std::size_t pixel = 0; pixel < pixels.size() / 4u; ++pixel) {
                    const float* rgba = pixels.data() + pixel * 4u;
                    pixels[pixel] = 0.2126f * rgba[0] + 0.7152f * rgba[1] + 0.0722f * rgba[2];
                }
                pixels.resize(pixels.size() / 4u);
                WriteDds(path, result.width, result.height, pixels, 1u);
            } else {
                WriteDds(path, result.width, result.height, pixels, 4u);
            }
        } catch (const std::exception& exception) {
            error = exception.what();
        }
        std::scoped_lock lock(job->mutex);
        if (job->state == State::Failed || job->state == State::Published) return;
        if (!error.empty()) {
            Fail(*job, error);
            return;
        }
        job->width = result.width;
        job->height = result.height;
        --job->outstanding;
        ++job->written;
        if (job->issuedFrames == job->frames && job->outstanding == 0u) {
            job->state = State::Published;
            spdlog::info("capture.hdr {}: wrote {} files of {}x{} over {} frames to '{}'", job->id, job->written, result.width,
                result.height, job->frames, job->path.string());
        }
    }

    static void OnRawRead(const std::shared_ptr<Job>& job, const std::filesystem::path& path, br::ReadbackCaptureResult&& result)
    {
        // Written outside the job's lock, as OnFrameRead.
        {
            std::scoped_lock lock(job->mutex);
            if (job->state == State::Failed || job->state == State::Published) return;
        }
        std::string error;
        try {
            if (result.layouts.empty() || result.height == 0u) throw std::runtime_error("raw readback has no footprint");
            const auto& layout = result.layouts.front();
            const std::size_t rows = result.height;
            const std::size_t pitch = static_cast<std::size_t>(layout.rowPitch);
            // The footprint has no row size: the format's texel size gives it. A pitch can hold several texel sizes'
            // aligned rows (narrow targets), so it is not guessed from the pitch.
            const std::size_t texel = rhi::FormatByteSize(result.format);
            if (texel == 0u) throw std::runtime_error("raw readback: format " + std::to_string(static_cast<int>(result.format)) + " has no texel size");
            const std::size_t rowBytes = static_cast<std::size_t>(result.width) * texel;
            if (rowBytes > pitch) throw std::runtime_error("raw readback: row wider than its pitch");
            const std::size_t offset = static_cast<std::size_t>(layout.offset);
            if (offset + pitch * (rows - 1u) + rowBytes > result.data.size()) throw std::runtime_error("raw readback footprint does not match its data");
            const auto partial = std::filesystem::path(path.string() + ".partial");
            {
                std::ofstream out(partial, std::ios::binary);
                for (std::size_t row = 0; row < rows; ++row) out.write(reinterpret_cast<const char*>(result.data.data() + offset + pitch * row), static_cast<std::streamsize>(rowBytes));
                if (!out) throw std::runtime_error("cannot write " + partial.string());
            }
            std::filesystem::rename(partial, path);
            std::ofstream(path.string() + ".json") << "{\"width\":" << result.width << ",\"height\":" << result.height << ",\"format\":"
                << static_cast<int>(result.format) << ",\"row_bytes\":" << rowBytes << ",\"rows\":" << rows << "}";
        } catch (const std::exception& exception) {
            error = exception.what();
        }
        std::scoped_lock lock(job->mutex);
        if (job->state == State::Failed || job->state == State::Published) return;
        if (!error.empty()) {
            Fail(*job, error);
            return;
        }
        job->width = result.width;
        job->height = result.height;
        --job->outstanding;
        ++job->written;
        if (job->issuedFrames == job->frames && job->outstanding == 0u) job->state = State::Published;
    }

    // Every read is converted and written off the thread that delivers readbacks (the render thread, ProcessCompleted):
    // converting a 2560x1600 frame to RGBA32F and writing it takes tens of milliseconds, a capture step's nine files about 0.6 s,
    // and every readback answered after it waits as long. Such a stall also changes what a scenario measures: a run of them
    // once left the next scene change rendering without its new casters' shadows. The job's state is under its mutex, and the
    // conversions and writes run outside it, since the render thread takes it every frame (Pump).
    template <class Work>
    static void OffDeliveryThread(Work&& work)
    {
        std::thread(std::forward<Work>(work)).detach();
    }

    // "average": adds a frame of a target to its sum; the last frame's read writes the mean (RGBA32F, or R32F luminance).
    static void AccumulateAverage(const std::shared_ptr<Job>& job, const std::filesystem::path& path, br::ReadbackCaptureResult&& result)
    {
        // Converted and written outside the job's lock: the frames' reads may arrive together, and the render thread takes it
        // every frame (Pump). A target's last frame leaves it outstanding until its mean is written.
        std::vector<float> pixels;
        std::string error;
        try {
            pixels = ToRgba32F(result);
        } catch (const std::exception& exception) {
            error = exception.what();
        }
        std::vector<float> mean;
        uint32_t width = 0, height = 0;
        {
            std::scoped_lock lock(job->mutex);
            if (job->state == State::Failed || job->state == State::Published) return;
            try {
                if (!error.empty()) throw std::runtime_error(error);
                auto& sum = job->sums[path];
                if (sum.frames == 0u) {
                    sum.rgba = std::move(pixels);
                    sum.width = result.width;
                    sum.height = result.height;
                } else {
                    if (result.width != sum.width || result.height != sum.height || pixels.size() != sum.rgba.size()) {
                        throw std::runtime_error("capture.hdr 'average': the target's size changed between frames");
                    }
                    for (std::size_t i = 0; i < pixels.size(); ++i) sum.rgba[i] += pixels[i];
                }
                job->width = result.width;
                job->height = result.height;
                if (++sum.frames == job->frames) {
                    mean = std::move(sum.rgba);
                    sum.rgba = {};
                    width = sum.width;
                    height = sum.height;
                } else {
                    --job->outstanding;
                    return;
                }
            } catch (const std::exception& exception) {
                Fail(*job, exception.what());
                return;
            }
        }
        try {
            const float scale = 1.0f / static_cast<float>(job->frames);
            for (float& value : mean) value *= scale;
            if (job->luminance) {
                for (std::size_t pixel = 0; pixel < mean.size() / 4u; ++pixel) {
                    const float* rgba = mean.data() + pixel * 4u;
                    mean[pixel] = 0.2126f * rgba[0] + 0.7152f * rgba[1] + 0.0722f * rgba[2];
                }
                mean.resize(mean.size() / 4u);
            }
            WriteDds(path, width, height, mean, job->luminance ? 1u : 4u);
        } catch (const std::exception& exception) {
            error = exception.what();
        }
        std::scoped_lock lock(job->mutex);
        if (job->state == State::Failed || job->state == State::Published) return;
        if (!error.empty()) {
            Fail(*job, error);
            return;
        }
        --job->outstanding;
        ++job->written;
        if (job->issuedFrames == job->frames && job->outstanding == 0u) {
            job->state = State::Published;
            spdlog::info("capture.hdr {}: wrote {} files of {}x{}, each the mean of {} frames, to '{}'", job->id, job->written,
                job->width, job->height, job->frames, job->path.string());
        }
    }

    static void OnRead(const std::shared_ptr<Job>& job, br::ReadbackCaptureResult&& result)
    {
        // Converted and written outside the job's lock, as OnFrameRead.
        {
            std::scoped_lock lock(job->mutex);
            if (job->state != State::Reading) return;
        }
        std::vector<float> pixels;
        std::string error;
        try {
            pixels = ToRgba32F(result);
        } catch (const std::exception& exception) {
            error = exception.what();
        }
        {
            std::scoped_lock lock(job->mutex);
            if (job->state != State::Reading) return;
            if (!error.empty()) {
                Fail(*job, error);
                return;
            }
            job->width = result.width;
            job->height = result.height;
            if (job->accumulation) {
                // The shader keeps rgb as the running average, so the radiance needs no division; alpha is the count.
                const auto [minimum, maximum] = SampleRange(pixels);
                job->samplesMin = minimum;
                job->samplesMax = maximum;
                if (job->spp > 0u && minimum < static_cast<float>(job->spp)) {
                    // A restart the counter did not see, or frames counted that never traced: wait for more and read again.
                    job->state = State::Waiting;
                    return;
                }
            }
        }
        try {
            WriteDds(job->path, result.width, result.height, pixels, 4u);
        } catch (const std::exception& exception) {
            error = exception.what();
        }
        std::scoped_lock lock(job->mutex);
        if (job->state != State::Reading) return;
        if (!error.empty()) {
            Fail(*job, error);
            return;
        }
        job->state = State::Published;
        spdlog::info("capture.hdr {}: wrote {}x{} {} to '{}' (samples {}..{})", job->id, result.width, result.height,
            job->target, job->path.string(), job->samplesMin, job->samplesMax);
    }

    static std::pair<float, float> SampleRange(const std::vector<float>& pixels)
    {
        float minimum = std::numeric_limits<float>::max(), maximum = 0.0f;
        for (std::size_t index = 3; index < pixels.size(); index += 4) {
            minimum = std::min(minimum, pixels[index]);
            maximum = std::max(maximum, pixels[index]);
        }
        return { pixels.empty() ? 0.0f : minimum, maximum };
    }

    static std::vector<float> ToRgba32F(const br::ReadbackCaptureResult& result)
    {
        if (result.layouts.empty()) throw std::runtime_error("texture readback has no footprint");
        std::size_t bytesPerPixel = 0;
        switch (result.format) {
        case rhi::Format::R32G32B32A32_Float: bytesPerPixel = 16; break;
        case rhi::Format::R16G16B16A16_Float: bytesPerPixel = 8; break;
        case rhi::Format::R32G32_Float: bytesPerPixel = 8; break; // The stochastic guide; written as (r, g, 0, 1).
        default: throw std::runtime_error("capture.hdr target has an unsupported format " + std::to_string(static_cast<int>(result.format)));
        }
        const auto& layout = result.layouts.front();
        const std::size_t tightPitch = static_cast<std::size_t>(result.width) * bytesPerPixel;
        const std::size_t rowPitch = static_cast<std::size_t>(layout.rowPitch);
        const std::size_t offset = static_cast<std::size_t>(layout.offset);
        // The footprint's total size does not pad the last row.
        if (result.height == 0 || rowPitch < tightPitch || offset + rowPitch * (result.height - 1) + tightPitch > result.data.size()) {
            throw std::runtime_error("texture readback footprint does not match its data");
        }
        std::vector<float> pixels(static_cast<std::size_t>(result.width) * result.height * 4u);
        for (std::uint32_t row = 0; row < result.height; ++row) {
            const std::byte* source = result.data.data() + offset + rowPitch * row;
            float* destination = pixels.data() + static_cast<std::size_t>(row) * result.width * 4u;
            if (bytesPerPixel == 16) {
                std::memcpy(destination, source, tightPitch);
            } else if (result.format == rhi::Format::R32G32_Float) {
                for (std::size_t pixel = 0; pixel < static_cast<std::size_t>(result.width); ++pixel) {
                    std::memcpy(destination + pixel * 4u, source + pixel * 2u * sizeof(float), 2u * sizeof(float));
                    destination[pixel * 4u + 2u] = 0.0f;
                    destination[pixel * 4u + 3u] = 1.0f;
                }
            } else {
                for (std::size_t channel = 0; channel < static_cast<std::size_t>(result.width) * 4u; ++channel) {
                    DirectX::PackedVector::HALF half;
                    std::memcpy(&half, source + channel * sizeof(half), sizeof(half));
                    destination[channel] = DirectX::PackedVector::XMConvertHalfToFloat(half);
                }
            }
        }
        return pixels;
    }

    // Written beside the target and renamed over it, so a file at the path is always a whole one.
    // channels 4: RGBA32F; 1: R32F.
    static void WriteDds(const std::filesystem::path& path, std::uint32_t width, std::uint32_t height, const std::vector<float>& pixels,
        std::uint32_t channels)
    {
        constexpr std::uint32_t kCaps = 0x1, kHeight = 0x2, kWidth = 0x4, kPitch = 0x8, kPixelFormat = 0x1000, kMipCount = 0x20000;
        constexpr std::uint32_t kFourCc = 0x4, kCapsTexture = 0x1000, kDimensionTexture2D = 3;
        std::array<std::uint32_t, 31> header{};
        header[0] = 124;
        header[1] = kCaps | kHeight | kWidth | kPitch | kPixelFormat | kMipCount;
        header[2] = height;
        header[3] = width;
        header[4] = width * 4u * channels;
        header[6] = 1; // mip count
        header[18] = 32; // pixel format size
        header[19] = kFourCc;
        header[20] = 0x30315844; // "DX10"
        header[26] = kCapsTexture;
        const std::array<std::uint32_t, 5> dx10{ static_cast<std::uint32_t>(channels == 1u ? DXGI_FORMAT_R32_FLOAT : DXGI_FORMAT_R32G32B32A32_FLOAT), kDimensionTexture2D, 0, 1, 0 };
        auto temporary = path;
        temporary += ".partial";
        {
            std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
            output.write("DDS ", 4);
            output.write(reinterpret_cast<const char*>(header.data()), sizeof(header));
            output.write(reinterpret_cast<const char*>(dx10.data()), sizeof(dx10));
            output.write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size() * sizeof(float)));
            output.flush();
            if (!output) throw std::runtime_error("failed to write " + temporary.string());
        }
        std::filesystem::rename(temporary, path);
    }

    std::mutex m_mutex;
    std::unordered_map<std::uint64_t, std::shared_ptr<Job>> m_jobs;
    std::uint64_t m_nextId = kFirstJobId;
};

} // namespace

class DemoStatisticalSamplingRun {
public:
    bool Initialize(
        const std::filesystem::path& configurationPath,
        const std::optional<std::string>& controlPipe,
        std::string& error)
    {
        try {
            m_configuration = br::telemetry::sampling::LoadConfiguration(configurationPath);
            br::telemetry::nvperf::CaptureConfiguration captureConfiguration;
            for (const auto& metric : m_configuration->metrics) {
                if (metric.source == br::telemetry::sampling::MeasurementSource::NvPerf) {
                    m_usesNvPerf = true;
                    captureConfiguration.metrics.push_back(metric.request);
                } else {
                    m_usesRenderGraphGpuTime = true;
                }
            }
            if (m_usesNvPerf && m_usesRenderGraphGpuTime) {
                error = "a sampling run cannot mix NVPerf and render-graph timestamp metrics";
                return false;
            }
            std::set<std::pair<std::string, std::string>> uniquePasses;
            std::optional<std::string> controllerQueue;
            if (m_usesNvPerf) {
                for (const auto& pass : m_configuration->passes) {
                    if (uniquePasses.emplace(pass.name, pass.queue).second) {
                        captureConfiguration.passes.push_back({ pass.name, pass.queue });
                    }
                    if (!pass.queue.empty()) {
                        if (controllerQueue && *controllerQueue != pass.queue) {
                            error = "one sampling run cannot capture passes from multiple queues";
                            return false;
                        }
                        controllerQueue = pass.queue;
                    }
                }
                if (controllerQueue) captureConfiguration.controllerQueue = *controllerQueue;
                if (!br::telemetry::nvperf::ConfigureCapture(captureConfiguration, error)) return false;
            }

            m_database = std::make_unique<br::telemetry::sampling::Database>();
            m_database->Open(*m_configuration);
            m_configurationPath = std::filesystem::absolute(configurationPath);
            m_persistent = controlPipe.has_value();
            if (controlPipe) {
                const int count = MultiByteToWideChar(CP_UTF8, 0, controlPipe->data(), static_cast<int>(controlPipe->size()), nullptr, 0);
                std::wstring pipeName(static_cast<std::size_t>(count), L'\0');
                MultiByteToWideChar(CP_UTF8, 0, controlPipe->data(), static_cast<int>(controlPipe->size()), pipeName.data(), count);
                m_controlServer.Start(std::move(pipeName));
                m_finished = true;
                m_finalized = true;
                spdlog::info("BasicRenderer sampling control server listening on '{}'", *controlPipe);
            } else {
                StartExperiment("command-line");
            }
            spdlog::info("BasicRenderer sampling: source={}",
                m_usesNvPerf ? "NVPerf" : "render-graph GPU timestamps");
            return true;
        } catch (const std::exception& exception) {
            error = exception.what();
            return false;
        }
    }

    [[nodiscard]] bool UsesNvPerf() const noexcept { return m_usesNvPerf; }

    // Stops the control pipe and closes the database, whose journal closing folds into its file.
    void Close()
    {
        m_controlServer.Stop();
        m_database.reset();
    }

    bool Enabled() const noexcept { return m_configuration.has_value(); }
    int ExitCode() const noexcept { return m_exitCode; }

    // Registers the control commands. Once, after the renderer is initialized; the pipe and scripts use them after that.
    void RegisterControlCommands(Renderer& renderer, HWND hwnd);
    br::diagnostics::ControlCommandRegistry& Commands() { return m_commands; }

    // The control pipe without a sampling configuration: every command but profile.run is available.
    void StartControlServer(const std::string& controlPipe)
    {
        const int count = MultiByteToWideChar(CP_UTF8, 0, controlPipe.data(), static_cast<int>(controlPipe.size()), nullptr, 0);
        std::wstring pipeName(static_cast<std::size_t>(count), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, controlPipe.data(), static_cast<int>(controlPipe.size()), pipeName.data(), count);
        m_controlServer.Start(std::move(pipeName));
        m_persistent = true;
        spdlog::info("BasicRenderer control server listening on '{}'", controlPipe);
    }

    void AfterFrame(Renderer& renderer, HWND hwnd)
    {
        PumpControlRequests();
        m_hdrCaptures.Pump(renderer);
        if (!m_configuration || m_finished) return;
        switch (m_phase) {
        case Phase::Warmup:
        {
            const auto readiness = BuildDemoSamplingReadiness(renderer);
            const auto signature = DemoSamplingSignature(readiness);
            const bool noPendingWork = std::ranges::all_of(readiness.values, [](const auto& entry) {
                static const std::set<std::string> nonBlocking{
                    "full_resolution_textures", "resident_clod_groups", "draw_records_allocated"
                };
                return nonBlocking.contains(entry.first) || entry.second == 0;
            });
            if (noPendingWork && signature == m_readinessSignature) ++m_readyStableFrames;
            else m_readyStableFrames = 0;
            // What keeps readiness from settling, every 5 s: pending work, or the signature moving.
            if (m_readyStableFrames == 0 && (ElapsedMs() >= m_lastReadinessLogMs + 5000u || ElapsedMs() < m_lastReadinessLogMs)) {
                m_lastReadinessLogMs = ElapsedMs();
                std::string blocking;
                for (const auto& [key, value] : readiness.values) {
                    blocking += key + "=" + std::to_string(value) + " ";
                }
                const auto scene = renderer.GetSamplingReadinessSnapshot();
                spdlog::info("BasicRenderer sampling: waiting for readiness ({}): {}(last scene task queued {:.2f} ms, ran {:.2f} ms)",
                    signature == m_readinessSignature ? "pending work" : "signature changed", blocking, scene.sceneTaskQueuedMs, scene.sceneTaskDurationMs);
            }
            m_readinessSignature = signature;
            if (m_readyStableFrames >= m_configuration->readyFrames) {
                renderer.SetDeterministicSamplingMode(true);
                br::telemetry::nvperf::SetStreamingSuppressed(true);
                m_phase = Phase::Settling;
                m_phaseFrames = 0;
                m_readinessDurationMs = ElapsedMs();
                spdlog::info("BasicRenderer sampling: readiness stable for {} frames after {} ms; deterministic settling started",
                    m_readyStableFrames, m_readinessDurationMs);
            } else if (ElapsedMs() >= m_configuration->readinessTimeoutMs) {
                Finish(renderer, "failed", "timed out waiting for stable readiness", hwnd, 8);
            }
            break;
        }
        case Phase::Settling:
            if (++m_phaseFrames >= m_configuration->settlingFrames) {
                if (m_usesNvPerf) ArmNextCapture(renderer, hwnd);
                else m_phase = Phase::RenderGraphSampling;
            }
            break;
        case Phase::Capturing:
            if (br::telemetry::nvperf::CaptureComplete()) ConsumeCapture(renderer, hwnd);
            break;
        case Phase::RenderGraphSampling:
            ConsumeRenderGraphSample(renderer, hwnd);
            break;
        }
    }

private:
    enum class Phase { Warmup, Settling, Capturing, RenderGraphSampling };

    std::uint64_t ElapsedMs() const;
    std::uint64_t m_lastReadinessLogMs = 0u;
    void StartExperiment(std::string label, Renderer* renderer = nullptr);
    const char* PhaseName() const;
    void PumpControlRequests();

    void ArmNextCapture(Renderer& renderer, HWND hwnd)
    {
        std::string error;
        m_captureReadiness = BuildDemoSamplingReadiness(renderer);
        m_captureSignature = DemoSamplingSignature(m_captureReadiness);
        if (!br::telemetry::nvperf::ArmCapture(m_nextOrdinal, error)) {
            Finish(renderer, "failed", "failed to arm NVPerf: " + error, hwnd, 3);
            return;
        }
        m_phase = Phase::Capturing;
        spdlog::info("BasicRenderer sampling: armed sample {}", m_nextOrdinal);
    }

    void ConsumeCapture(Renderer& renderer, HWND hwnd)
    {
        auto capture = br::telemetry::nvperf::TakeCaptureResult();
        if (!capture) {
            Finish(renderer, "failed", "NVPerf completed without a capture result", hwnd, 4);
            return;
        }

        br::telemetry::sampling::SampleRecord sample;
        sample.ordinal = m_nextOrdinal++;
        sample.startFrame = capture->startFrame;
        sample.endFrame = capture->endFrame;
        sample.before = m_captureReadiness;
        sample.after = BuildDemoSamplingReadiness(renderer);
        sample.capture = std::move(*capture);
        if (!sample.capture.success) {
            sample.rejectionReason = sample.capture.error.empty() ? "NVPerf capture failed" : sample.capture.error;
        } else if (DemoSamplingSignature(sample.after) != m_captureSignature) {
            sample.rejectionReason = "workload-defining state changed during capture";
        } else {
            sample.measurements = br::telemetry::sampling::SelectMeasurements(
                *m_configuration, sample.capture, sample.rejectionReason);
        }
        sample.accepted = sample.rejectionReason.empty();
        CommitSample(std::move(sample), renderer, hwnd);
    }

    void ConsumeRenderGraphSample(Renderer& renderer, HWND hwnd)
    {
        const auto* graph = renderer.GetRenderGraph();
        const auto* service = graph ? graph->GetStatisticsService() : nullptr;
        if (!service) {
            Finish(renderer, "failed", "render graph statistics service is unavailable", hwnd, 6);
            return;
        }
        // A copy: builds register passes on the build thread.
        const auto passStats = service->SnapshotPassStats();
        std::vector<br::telemetry::sampling::PassTiming> timings;
        timings.reserve(passStats.names.size());
        for (std::size_t index = 0; index < (std::min)(passStats.names.size(), passStats.stats.size()); ++index) {
            timings.push_back({ passStats.names[index], passStats.stats[index].gpuTimeMs, passStats.stats[index].gpuSampleSerial });
        }
        br::telemetry::sampling::SampleRecord sample;
        using Result = br::telemetry::sampling::RenderGraphSampler::Result;
        const auto result = m_renderGraphSampler.Take(*m_configuration, timings, std::chrono::steady_clock::now(), sample);
        if (result == Result::TimedOut) {
            Finish(renderer, "failed", "timed out waiting for fresh render-graph GPU timestamps", hwnd, 7);
        }
        if (result != Result::Sampled) return;
        sample.ordinal = m_nextOrdinal++;
        sample.before = BuildDemoSamplingReadiness(renderer);
        sample.after = sample.before;
        CommitSample(std::move(sample), renderer, hwnd);
    }

    void CommitSample(br::telemetry::sampling::SampleRecord sample, Renderer& renderer, HWND hwnd)
    {
        m_database->RecordSample(m_experimentId, sample);
        m_samples.push_back(std::move(sample));
        m_summaries = br::telemetry::sampling::ComputeSummaries(*m_configuration, m_samples);
        m_database->ReplaceSummaries(m_experimentId, m_summaries);

        const auto accepted = static_cast<std::uint32_t>(std::ranges::count_if(
            m_samples, [](const auto& item) { return item.accepted; }));
        const auto& recorded = m_samples.back();
        spdlog::info(
            "BasicRenderer sampling: sample {} {} (accepted={}, attempted={}){}",
            recorded.ordinal,
            recorded.accepted ? "accepted" : "rejected",
            accepted,
            m_samples.size(),
            recorded.rejectionReason.empty() ? std::string{} : ": " + recorded.rejectionReason);

        if (accepted >= m_configuration->minimumSamples &&
            br::telemetry::sampling::AllRequiredTargetsConverged(*m_configuration, m_summaries)) {
            Finish(renderer, "complete", "all required targets converged", hwnd, 0);
        } else if (accepted >= m_configuration->maximumSamples) {
            Finish(renderer, "complete", "maximum accepted sample count reached", hwnd, 0);
        } else if (m_samples.size() >= static_cast<std::size_t>(m_configuration->maximumSamples) * 3u) {
            Finish(renderer, "failed", "maximum capture attempts reached", hwnd, 5);
        } else if (m_usesNvPerf) {
            ArmNextCapture(renderer, hwnd);
        }
    }

    void Finish(Renderer& renderer, const char* status, std::string reason, HWND hwnd, int exitCode)
    {
        // Back to normal frames: deterministic mode (frame time 0) changes what temporal passes such as Ray
        // Reconstruction produce, so it must not outlive the run.
        renderer.SetDeterministicSamplingMode(false);
        br::telemetry::nvperf::SetStreamingSuppressed(false);
        m_finished = true;
        m_finalized = true;
        m_stoppingReason = reason;
        m_exitCode = exitCode;
        const auto readinessDuration = m_readinessDurationMs;
        if (m_database) {
            m_database->ReplaceSummaries(m_experimentId, m_summaries);
            m_database->FinishExperiment(m_experimentId, status, reason);
            br::telemetry::sampling::WriteLastRunSummary(
                *m_configuration,
                m_experimentId,
                readinessDuration,
                m_samples.empty() ? 0 : m_samples.back().capture.scheduledPasses,
                m_samples,
                m_summaries,
                reason);
        }
        spdlog::info("BasicRenderer sampling: {} ({}) report='{}'", status, reason, m_configuration->summaryPath.string());
        if (!m_persistent) PostMessage(hwnd, WM_CLOSE, 0, 0);
    }

    Phase m_phase{ Phase::Warmup };
    std::optional<br::telemetry::sampling::Configuration> m_configuration;
    std::unique_ptr<br::telemetry::sampling::Database> m_database;
    std::vector<br::telemetry::sampling::SampleRecord> m_samples;
    std::vector<br::telemetry::sampling::Summary> m_summaries;
    br::telemetry::sampling::ReadinessSnapshot m_captureReadiness;
    std::string m_captureSignature;
    std::chrono::steady_clock::time_point m_startedAt{};
    std::filesystem::path m_configurationPath;
    br::telemetry::sampling::ControlServer m_controlServer;
    br::diagnostics::ControlCommandRegistry m_commands;
    DemoHdrCaptures m_hdrCaptures;
    std::string m_readinessSignature;
    std::string m_stoppingReason;
    std::uint32_t m_phaseFrames{ 0 };
    std::uint32_t m_readyStableFrames{ 0 };
    std::uint64_t m_readinessDurationMs{ 0 };
    std::uint32_t m_nextOrdinal{ 1 };
    std::int64_t m_experimentId{ 0 };
    int m_exitCode{ 0 };
    bool m_finished{ true };   // No experiment is running until StartExperiment.
    bool m_finalized{ true };
    bool m_persistent{ false };
    bool m_usesNvPerf{ false };
    bool m_usesRenderGraphGpuTime{ false };
    br::telemetry::sampling::RenderGraphSampler m_renderGraphSampler;
};

constexpr std::string_view DemoCameraStatePath = "logs/demo_camera_state.json";

struct DemoCameraState {
    bool rememberCameraPose = false;
    std::optional<DirectX::XMFLOAT3> position;
    std::optional<DirectX::XMFLOAT4> rotation;
};

bool IsFinite(const DirectX::XMFLOAT3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

bool IsFinite(const DirectX::XMFLOAT4& value) {
    return std::isfinite(value.x) && std::isfinite(value.y)
        && std::isfinite(value.z) && std::isfinite(value.w);
}

DemoCameraState LoadDemoCameraState() {
    DemoCameraState state;
    std::ifstream input(DemoCameraStatePath.data());
    if (!input) {
        return state;
    }

    try {
        const auto document = nlohmann::json::parse(input);
        state.rememberCameraPose = document.value("rememberCameraPose", false);
        if (!state.rememberCameraPose) {
            return state;
        }

        const auto& position = document.at("position");
        const auto& rotation = document.at("rotation");
        if (!position.is_array() || position.size() != 3
            || !rotation.is_array() || rotation.size() != 4) {
            throw std::runtime_error("position or rotation has an invalid shape");
        }

        DirectX::XMFLOAT3 loadedPosition{
            position.at(0).get<float>(),
            position.at(1).get<float>(),
            position.at(2).get<float>() };
        DirectX::XMFLOAT4 loadedRotation{
            rotation.at(0).get<float>(),
            rotation.at(1).get<float>(),
            rotation.at(2).get<float>(),
            rotation.at(3).get<float>() };
        if (!IsFinite(loadedPosition) || !IsFinite(loadedRotation)) {
            throw std::runtime_error("position or rotation contains a non-finite value");
        }

        const float rotationLengthSquared =
            loadedRotation.x * loadedRotation.x
            + loadedRotation.y * loadedRotation.y
            + loadedRotation.z * loadedRotation.z
            + loadedRotation.w * loadedRotation.w;
        if (rotationLengthSquared < 1.0e-8f) {
            throw std::runtime_error("rotation is not a usable quaternion");
        }

        DirectX::XMStoreFloat4(
            &loadedRotation,
            DirectX::XMQuaternionNormalize(DirectX::XMLoadFloat4(&loadedRotation)));
        state.position = loadedPosition;
        state.rotation = loadedRotation;
    }
    catch (const std::exception& error) {
        spdlog::warn(
            "Could not load remembered demo camera pose from '{}': {}",
            DemoCameraStatePath,
            error.what());
        state.position.reset();
        state.rotation.reset();
    }
    return state;
}

void SaveDemoCameraState(Scene& scene, bool rememberCameraPose) {
    nlohmann::json document{
        { "rememberCameraPose", rememberCameraPose }
    };

    if (rememberCameraPose && scene.HasUsablePrimaryCamera()) {
        DirectX::XMFLOAT3 position;
        DirectX::XMFLOAT4 rotation;
        DirectX::XMStoreFloat3(
            &position,
            scene.GetPrimaryCamera().get<Components::Position>().pos);
        DirectX::XMStoreFloat4(
            &rotation,
            DirectX::XMQuaternionNormalize(
                scene.GetPrimaryCamera().get<Components::Rotation>().rot));
        document["position"] = { position.x, position.y, position.z };
        document["rotation"] = { rotation.x, rotation.y, rotation.z, rotation.w };
    }

    std::ofstream output(DemoCameraStatePath.data(), std::ios::trunc);
    if (!output) {
        spdlog::warn(
            "Could not open '{}' to save the demo camera pose",
            DemoCameraStatePath);
        return;
    }
    output << document.dump(2) << '\n';
    if (!output) {
        spdlog::warn(
            "Could not write the demo camera pose to '{}'",
            DemoCameraStatePath);
    }
}

// BasicRenderer.launch.json beside the exe, when present, gives a bare launch the setup a wrapper script would: a debugger
// or profiler (Nsight) starting the exe with no arguments and its own environment.
//   { "environment": { "NAME": "value", ... }, "arguments": "--script ..." }
// An environment entry never replaces a variable the process already has. The arguments are used only when the command line
// is empty. The file is optional; the demo doesn't ship one.
struct DemoLaunchDefaults {
    std::string commandLine;
    bool loaded = false;
    std::string error;
    std::vector<std::string> appliedEnvironment;
    bool usedArguments = false;
};

DemoLaunchDefaults ApplyDemoLaunchDefaults(std::string_view commandLine)
{
    DemoLaunchDefaults result;
    result.commandLine = std::string(commandLine);
    std::ifstream file("BasicRenderer.launch.json");
    if (!file) return result;
    nlohmann::json launch;
    try {
        launch = nlohmann::json::parse(file, nullptr, true, true);
    } catch (const std::exception& e) {
        result.error = e.what();
        return result;
    }
    result.loaded = true;
    if (const auto environment = launch.find("environment"); environment != launch.end() && environment->is_object()) {
        for (const auto& [name, value] : environment->items()) {
            if (!value.is_string()) continue;
            char* existing = nullptr;
            size_t existingLength = 0;
            const bool present = _dupenv_s(&existing, &existingLength, name.c_str()) == 0 && existing != nullptr;
            std::free(existing);
            if (present) continue;
            const std::string text = value.get<std::string>();
            if (_putenv_s(name.c_str(), text.c_str()) == 0) result.appliedEnvironment.push_back(name + "=" + text);
        }
    }
    if (commandLine.find_first_not_of(" 	") == std::string_view::npos) {
        if (const auto arguments = launch.find("arguments"); arguments != launch.end() && arguments->is_string()) {
            result.commandLine = arguments->get<std::string>();
            result.usedArguments = true;
        }
    }
    return result;
}

} // namespace

// The demo's preprocess (--preprocess; Materials_Overhaul_Plan.md §11.5 OP9.7): BasicRenderer's preprocess, device-free (DXC
// only) until its last step, the GPU pipelines (br::assets::BuildRecordedPipelines), which scripts/deploy_demo.ps1 runs after a
// build so that a launch of the packaged demo compiles nothing.
// WinMain has registered what every launch registers (the overlay source, the kinds, every module's shader prefixes:
// a shader's store key covers the whole prefix table). This replays the compile manifest (every pipeline a launch compiled, after
// the shader edits since), then compiles the demo's program set (br::assets::PreprocessMaterialPrograms): every material of the
// documents under --preprocess-documents (as material.program compiles them), known usage (every program a launch registered),
// the terrain and proxy programs, against the registry with each opt-in provider library a launch may register. The log says what
// it did; the exit code is 1 when a shader did not compile.
#if BASICRENDERER_DEMO_HAS_MTLX
std::shared_ptr<const ::org::materials::mtlx::Libraries> DemoMtlxLibraries();
#endif

int RunDemoPreprocess(std::string_view commandLine, const std::filesystem::path& exampleProvidersShaders, org::modules::IModuleHost& moduleHost)
{
    const auto start = std::chrono::steady_clock::now();
    spdlog::info("Demo preprocess: started (cache root {})", org::clod::GetCacheRootPath().string());
    br::TaskSchedulerManager::Config schedulerConfig{};
    schedulerConfig.reserveRenderCpu = false; // no render thread: every core
    br::TaskSchedulerManager::GetInstance().Initialize(schedulerConfig);
    br::assets::RegisterHeadlessStaticImportSettings();
    br::assets::InitializeShaderArtifactCompiler();
    org::materials::slab::SetReferenceTableCacheProvider([] { return org::clod::GetCacheRootPath() / L"slab_reference_tables"; });

    // With the documents the run sees all of the demo's content, so what it requests becomes the store's protected set.
    const bool completeContent = FindCommandLinePath(commandLine, "--preprocess-documents").has_value();
    if (completeContent) br::assets::BeginProtectedShaderArtifacts("demo preprocess");

    const br::assets::RecordedShaderArtifacts recorded = br::assets::PrecompileRecordedShaderArtifacts();
    spdlog::info("Demo preprocess: recorded shader bundles: {}", recorded.Describe());

    const br::textures::TextureCacheCheck textures = br::textures::CheckTextureCache();
    spdlog::info("Demo preprocess: {} cached textures, {} read, {} damaged and removed", textures.files, textures.read, textures.damaged);

    // The contributors' passes: their shaders name their own material program and its block, which no program bin of the material
    // preprocess covers and which change with the generator, so a recorded line may name an older one. From their descriptions,
    // against the base registry (the opt-in provider libraries are registered below) as a launch without them compiles.
    std::vector<org::modules::ComputePipelineDesc> contributors;
    if (const auto* interfaces = moduleHost.GetService<org::modules::IShaderInterfaceService>())
        contributors.push_back(org::hair::HairResolvePipelineDesc(*interfaces));
    std::string contributorError;
    std::ranges::move(br::example_contributor::BrExampleContributorPipelineDescs(moduleHost, &contributorError), std::back_inserter(contributors));
    const std::size_t contributorFailures = br::assets::PrecompileComputePipelines(contributors) + (contributorError.empty() ? 0u : 1u);
    spdlog::info("Demo preprocess: {} contributor pipelines ({} failed)", contributors.size(), contributorFailures);

    br::assets::MaterialProgramPreprocess request;
    std::size_t documents = 0, documentErrors = 0;
#if BASICRENDERER_DEMO_HAS_MTLX
    if (const auto directory = FindCommandLinePath(commandLine, "--preprocess-documents")) {
        const auto libraries = DemoMtlxLibraries();
        std::error_code error;
        std::vector<std::filesystem::path> files;
        for (std::filesystem::recursive_directory_iterator it(*directory, error), end; !error && it != end; it.increment(error)) {
            if (it->is_regular_file() && it->path().extension() == ".mtlx") files.push_back(it->path());
        }
        std::ranges::sort(files);
        for (const auto& file : files) {
            if (!libraries) break;
            const ::org::materials::mtlx::LoadResult loaded = ::org::materials::mtlx::LoadFile(*libraries, file.string());
            ++documents;
            if (loaded.materials.empty() || loaded.HasErrors()) ++documentErrors;
            for (const auto& material : loaded.materials) {
                if (material.proxy) continue;
                br::assets::MaterialProgramContent content;
                content.name = file.filename().string() + "#" + material.name;
                content.graph = std::make_shared<const org::materials::graph::MaterialGraph>(material.graph);
                content.options = "plain"; // as material.program compiles them
                request.content.push_back(std::move(content));
            }
        }
        if (!libraries) spdlog::error("Demo preprocess: the MaterialX libraries do not load; no documents compiled");
    }
#else
    (void)commandLine;
#endif
    // The scenarios' USD files, imported as a launch imports them (USDLoader::LoadImportedAssetFromFile under the runtime's
    // asset key, as CLodCacheTool does, device-free): their material manifests are written, so the first launch after a
    // converter fingerprint move reads the cache instead of importing fresh. Their materials' programs are content.
    std::size_t usdFiles = 0, usdFailures = 0, usdMaterials = 0, usdGaps = 0;
    if (const auto directory = FindCommandLinePath(commandLine, "--preprocess-documents")) {
        std::error_code error;
        std::vector<std::filesystem::path> files;
        for (std::filesystem::recursive_directory_iterator it(*directory, error), end; !error && it != end; it.increment(error)) {
            std::string extension = it->path().extension().string();
            std::ranges::transform(extension, extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (it->is_regular_file() && (extension == ".usd" || extension == ".usda" || extension == ".usdc" || extension == ".usdz"))
                files.push_back(it->path());
        }
        std::ranges::sort(files);
        for (const auto& file : files) {
            ++usdFiles;
            std::string why;
            std::vector<std::shared_ptr<Material>> materials;
            if (!USDLoader::PreprocessImportUsdFile(file.string(), why, &materials)) {
                ++usdFailures;
                spdlog::error("Demo preprocess: USD import of {} failed: {}", file.string(), why);
                continue;
            }
            br::assets::LoweredMaterialDescriptions lowered = br::assets::LowerMaterials(materials);
            usdMaterials += lowered.descriptions;
            usdGaps += lowered.gaps;
            for (auto& content : lowered.content) content.name = file.filename().string() + "#" + content.name;
            std::ranges::move(lowered.content, std::back_inserter(request.content));
        }
        spdlog::info("Demo preprocess: {} USD files imported ({} failed), {} materials ({} not covered)", usdFiles, usdFailures, usdMaterials, usdGaps);
    }
    // The scenarios' glTF files: each material's program as a launch builds it from its arguments (LowerGltfFileMaterials,
    // the current glTF builder). Known usage alone holds the graphs older builds made, so a change
    // to the builder (BuildGltfMaterial) left the first launch compiling the new programs.
    std::size_t gltfFiles = 0, gltfFailures = 0, gltfMaterials = 0, gltfGaps = 0;
    if (const auto directory = FindCommandLinePath(commandLine, "--preprocess-documents")) {
        std::error_code error;
        std::vector<std::filesystem::path> files;
        for (std::filesystem::recursive_directory_iterator it(*directory, error), end; !error && it != end; it.increment(error)) {
            std::string extension = it->path().extension().string();
            std::ranges::transform(extension, extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (it->is_regular_file() && (extension == ".glb" || extension == ".gltf")) files.push_back(it->path());
        }
        std::ranges::sort(files);
        for (const auto& file : files) {
            ++gltfFiles;
            try {
                br::assets::LoweredMaterialDescriptions lowered = br::assets::LowerGltfFileMaterials(file.string());
                gltfMaterials += lowered.descriptions;
                gltfGaps += lowered.gaps;
                std::ranges::move(lowered.content, std::back_inserter(request.content));
            } catch (const std::exception& e) {
                ++gltfFailures;
                spdlog::error("Demo preprocess: glTF materials of {} failed: {}", file.string(), e.what());
            }
        }
        spdlog::info("Demo preprocess: {} glTF files, {} materials ({} not covered; {} files failed)", gltfFiles, gltfMaterials, gltfGaps, gltfFailures);
    }
    // The registries a launch may compile against: the base, with the demo splats (BR_DEMO_SPLATS), with the example providers
    // too (BR_DEMO_EXAMPLE_PROVIDERS). Content compiles against the fullest; a known program against the one that binds exactly
    // its link (its archive entry's bound providers and unbound names).
    const auto base = br::assets::ContentProgramProviderSnapshot();
    br::demo_splats::RegisterBrDemoSplats();
    const auto splats = br::assets::ContentProgramProviderSnapshot();
    br::example_providers::RegisterBrExampleProviders(exampleProvidersShaders);
    request.providers = { br::assets::ContentProgramProviderSnapshot(), base, splats };
    // Without the documents' directory the run has seen none of the demo's content: it ages no archived program.
    request.completeContent = completeContent;
    const br::assets::ContentMaterialPrograms programs = br::assets::PreprocessMaterialPrograms(request);
    spdlog::info("Demo preprocess: {} documents ({} with no material); material programs: {}", documents, documentErrors, programs.Describe());
    for (std::size_t i = 0; i < programs.derivedFailures.size() && i < 8u; ++i)
        spdlog::error("Demo preprocess: derived shader did not compile: {}", programs.derivedFailures[i]);
    spdlog::info("Demo preprocess: {}", br::assets::FinishShaderArtifactBatch("demo preprocess"));
    const bool failed = !programs.derivedFailures.empty() || recorded.switchableFailed != 0u || contributorFailures != 0u;
    if (completeContent) {
        // Stricter than the exit code: content that did not load gave no programs, so the set would lack them.
        if (!failed && documentErrors == 0u && usdFailures == 0u && gltfFailures == 0u && programs.failed == 0u) {
            br::assets::CommitProtectedShaderArtifacts("demo preprocess", br::assets::ProtectedShaderArtifacts::Replace);
        } else {
            spdlog::warn("Demo preprocess: the shader store's protected set stays as it was: the run had failures");
        }
    }
    // The one step that needs a GPU: this executable is the one that renders, so what the driver caches here serves its launches.
    br::assets::BuildRecordedPipelines();
    br::TaskSchedulerManager::GetInstance().Cleanup();
    spdlog::info("Demo preprocess: {} in {:.1f} s", failed ? "FAILED" : "done",
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
    return failed ? 1 : 0;
}

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPSTR lpCmdLine, int nShowCmd) {
    //tracy::SetThreadName("Main");

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    // What the demo loads (shaders, textures) and writes (logs, cache) is beside the exe: run from there, however it was
    // started (a shortcut's working folder, another directory's command line).
    {
        wchar_t exePath[MAX_PATH] = {};
        if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) != 0) {
            std::error_code error;
            std::filesystem::current_path(std::filesystem::path(exePath).parent_path(), error);
        }
    }
    // Before anything reads the environment (the log path below, the renderer's settings, scenarios).
    const DemoLaunchDefaults launchDefaults = ApplyDemoLaunchDefaults(lpCmdLine ? std::string_view(lpCmdLine) : std::string_view{});
    std::filesystem::path logPath = "logs/log.txt";
    char* configuredLogPath = nullptr;
    size_t configuredLogPathLength = 0;
    if (_dupenv_s(&configuredLogPath, &configuredLogPathLength, "BASICRENDERER_LOG_PATH") == 0 &&
        configuredLogPath != nullptr && configuredLogPath[0] != '\0') {
        logPath = configuredLogPath;
    }
    std::free(configuredLogPath);
    if (const auto parentPath = logPath.parent_path(); !parentPath.empty()) {
        std::filesystem::create_directories(parentPath);
    }
    std::filesystem::remove(logPath);
    auto file_logger = spdlog::basic_logger_mt("file_logger", logPath.string(), true);
    spdlog::set_default_logger(file_logger);
    file_logger->flush_on(spdlog::level::info);

    if (!launchDefaults.error.empty()) {
        spdlog::error("BasicRenderer.launch.json: {}", launchDefaults.error);
    } else if (launchDefaults.loaded) {
        spdlog::info("BasicRenderer.launch.json: environment [{}]{}", [&] {
            std::string joined;
            for (const auto& entry : launchDefaults.appliedEnvironment) joined += (joined.empty() ? "" : ", ") + entry;
            return joined;
        }(), launchDefaults.usedArguments ? ", arguments '" + launchDefaults.commandLine + "'" : std::string());
    }
    const std::string_view commandLine = launchDefaults.commandLine;
    const DemoCameraState cameraState = LoadDemoCameraState();
    DemoStatisticalSamplingRun statisticalSampling;
    if (const auto samplingConfig = FindCommandLinePath(commandLine, "--sampling-config")) {
        std::string samplingError;
        const auto samplingPipe = FindCommandLineValue(commandLine, "--sampling-control-pipe");
        if (!statisticalSampling.Initialize(*samplingConfig, samplingPipe, samplingError)) {
            spdlog::critical("BasicRenderer sampling initialization failed: {}", samplingError);
            return 2;
        }
        // Streamline may open its own NVIDIA device-level sampling session.
        // NVPerf replay capture requires exclusive ownership of that context.
        // BASICRENDERER_SAMPLING_KEEP_STREAMLINE=1 keeps it (and so DLSS and Ray
        // Reconstruction) for a control-pipe run whose config doesn't use NVPerf.
        const char* keepStreamline = std::getenv("BASICRENDERER_SAMPLING_KEEP_STREAMLINE");
        if (statisticalSampling.UsesNvPerf() || !keepStreamline || keepStreamline[0] != '1') {
            _putenv_s("BASICRENDERER_DISABLE_STREAMLINE", "1");
        }
        // Device creation happens after sampling configuration is loaded. Mirror
        // environment-triggered NVPerf startup so diagnostics builds do not enable
        // the D3D12 debug layer, which makes Queue_BeginSession invalid.
        if (statisticalSampling.UsesNvPerf()) {
            _putenv_s("BASICRENDERER_NVPERF_CAPTURE", "1");
        }
    }
    const bool pipelineReplacementSmokeTest =
        commandLine.find("--pipeline-replacement-smoke-test") != std::string_view::npos;
    const bool clodGraphRebuildSmokeTest =
        commandLine.find("--clod-graph-rebuild-smoke-test") != std::string_view::npos;
    const bool clodStreamingCleanupTest =
        commandLine.find("--clod-streaming-cleanup-test") != std::string_view::npos;
    const bool clodVsmCpuBenchmark =
        commandLine.find("--clod-vsm-cpu-benchmark") !=
        std::string_view::npos;
    const bool clodStreamingStressTest =
        commandLine.find("--clod-streaming-stress-test") != std::string_view::npos ||
        clodStreamingCleanupTest;
    const bool vsmOrbitTest =
        commandLine.find("--vsm-orbit-test") != std::string_view::npos;
    const bool vsmRetreatTest =
        commandLine.find("--vsm-retreat-test") != std::string_view::npos;
    const bool vsmPageStateTest =
        commandLine.find("--vsm-page-state") != std::string_view::npos;
    const bool vsmRerenderedTest =
        commandLine.find("--vsm-rerendered") != std::string_view::npos;
    const bool graphRebuildSmokeTest =
        pipelineReplacementSmokeTest || clodGraphRebuildSmokeTest || clodStreamingStressTest;

    ConfigureMainRenderThreadScheduling();

    crashlog::InstallTerminateHandler();

    static spdlog_streambuf sci{ file_logger };
    std::cout.rdbuf(&sci);
    std::cerr.rdbuf(&sci);

    HINSTANCE hGetPixDLL = LoadLibrary(L"WinPixEventRuntime.dll");

    if (!hGetPixDLL) {
        spdlog::warn("could not load the PIX library");
    }
#if BUILD_TYPE == BUILD_TYPE_DEBUG
    HMODULE pixLoaded = PIXLoadLatestWinPixGpuCapturerLibrary();
    if (!pixLoaded) {
        // Print the error code for debugging purposes
        spdlog::warn("Could not load PIX! Error: {}", GetLastError());
    }
#endif

    SetDllDirectoryA(".\\D3D\\");

    g_rendererInputDisabled = commandLine.find("--no-input") != std::string_view::npos;
    if (g_rendererInputDisabled) spdlog::info("--no-input: keyboard and mouse input are ignored");
    // --preprocess (OP9.7): no window and no renderer (RunDemoPreprocess).
    const bool demoPreprocess = HasCommandLineOption(commandLine, "--preprocess");
    // --window-size <width>x<height>: a small window instead of the whole monitor.
    std::optional<SIZE> windowSize;
    if (const auto text = FindCommandLineOptionValue(commandLine, "--window-size")) {
        SIZE size{};
        if (std::sscanf(text->c_str(), "%ldx%ld", &size.cx, &size.cy) == 2 && size.cx > 0 && size.cy > 0) windowSize = size;
        else spdlog::error("--window-size '{}': expected <width>x<height>", *text);
    }
    HWND hwnd = demoPreprocess ? nullptr : InitWindow(hInstance, nShowCmd, windowSize);

    spdlog::info(demoPreprocess ? "preprocessing..." : "initializing renderer...");
    RECT clientRect{};
    if (hwnd) GetClientRect(hwnd, &clientRect);
    UINT x_res = clientRect.right - clientRect.left;
    UINT y_res = clientRect.bottom - clientRect.top;
    if (windowSize) spdlog::info("--window-size: the window shows {}x{}", x_res, y_res);

    // Initialize Nvidia Streamline

    if (clodStreamingStressTest) {
        // Keep the coordinator stress signal independent of vendor upscaler
        // lifecycle behavior across repeated graph replacement.
        _putenv_s("BASICRENDERER_DISABLE_STREAMLINE", "1");
    }
    // Strand hair (Plugins/Hair, docs/hair.md). Its passes feed visibility work, so they are Visibility's.
    // Hair is an ORG module: it reaches the renderer through the module host's services, its shader interfaces (the
    // renderer's HLSL for lighting, surfaces, shadows) and its bindings (logical names and symbolic anchors to the renderer's).
    // The demo's overlay source (docs/material/Materials_Overhaul_Plan.md §7, OP7.1): "demo.ground", the materials module's plane
    // source (a horizontal plane holding one slab; ORGMaterials/OverlaySources.h), MixOver. Registered before anything compiles a
    // program (the hair contributor below does), so every program carries its overlay plans and every kernel composes; objects
    // opt in with material.overlay. BR_DEMO_OVERLAY_SOURCES=0 registers none (kernels without the compose step).
    if (const char* overlays = std::getenv("BR_DEMO_OVERLAY_SOURCES"); !overlays || overlays[0] != '0') {
        std::string error;
        if (!br::render::RegisterMaterialOverlaySource(::org::materials::PlaneOverlaySource("demo.ground"), &error)) {
            spdlog::error("demo.ground overlay source: {}", error);
        }
    }
    // The example module's slab kinds (Plugins/ExampleMaterialKinds: two closure kinds and a closure extension from outside the
    // materials module; P5b.5, OP8.1), registered through the module's own registration before the module host closes kind
    // registration and generates the kinds' dispatch (BrModuleShaderRoots.cpp).
    // BR_DEMO_EXAMPLE_KINDS=0 leaves them out. With BR_DEMO_THIN_MEDIUM=0 as well, no closure kind is registered, as in SARP: shaders
    // compile their packed-closure forms then (slab/formPermutation.hlsli), so measurements for SARP need both.
    if (const char* example = std::getenv("BR_DEMO_EXAMPLE_KINDS"); !example || example[0] != '0') {
        example_kinds::RegisterExampleKinds(br::shaderstore::SourceRoot() / "ExampleKindsShaders");
        spdlog::info("registered the example material kinds");
    }
    // The materials module's extension kinds (THIN_FILM, ANISOTROPY, F82, INTERIOR) are built in since OP10.1 (org::materials::RegisterShaderRoots
    // registers them for every host); registering them here as well makes them visible to anything the demo imports first.
    ::org::materials::RegisterBuiltInExtensionKinds();
    // The materials module's thin scattering medium (D139: THIN_MEDIUM, a closure kind with its own cover role), opt-in per host.
    // BR_DEMO_THIN_MEDIUM=0 leaves it out: the registered kinds' dispatch is then what it was before D139, so every shader is the
    // one the store already holds (the A/B of its cost on content without it).
    if (const char* thin = std::getenv("BR_DEMO_THIN_MEDIUM"); !thin || thin[0] != '0') {
        ::org::materials::RegisterThinMediumKind();
    }
    // The example module's material providers (Plugins/ExampleMaterialProviders, OP8.3: a function, a world-planar view its own pass
    // writes and a geometry stream), opt-in: BR_DEMO_EXAMPLE_PROVIDERS=startup registers its provider library now, =late only when
    // example.providers {register: true} asks (mid-run registration: the programs that named its providers unbound recompile and
    // rebind). Either adds its prefix (before anything compiles) and its wetness pass.
    const std::filesystem::path exampleProvidersShaders = br::shaderstore::SourceRoot() / "ExampleProvidersShaders";
    const std::string exampleProvidersMode = [] {
        const char* mode = std::getenv("BR_DEMO_EXAMPLE_PROVIDERS");
        return std::string(mode ? mode : "");
    }();
    const bool exampleProviders = !demoPreprocess && (exampleProvidersMode == "startup" || exampleProvidersMode == "late");
    // Its prefix in every launch and the preprocess (OP9.7): a shader's store key covers the whole prefix table, so one table for
    // every launch lets one preprocess serve them all.
    br::example_providers::RegisterBrExampleProvidersShaderRoot(exampleProvidersShaders);
    if (exampleProviders) {
        if (exampleProvidersMode == "startup") br::example_providers::RegisterBrExampleProviders(exampleProvidersShaders);
        spdlog::info("Demo: example material providers ({})", exampleProvidersMode);
    }
    // The demo's record list provider demo.splats (OP9.2: splat records holding texture handles over the ground near the origin),
    // opt-in: BR_DEMO_SPLATS=1 registers its provider library now (before anything compiles) and adds its upload pass;
    // demo.splats switches it and names its textures.
    const bool demoSplats = [&] {
        const char* value = std::getenv("BR_DEMO_SPLATS");
        return !demoPreprocess && value && value[0] == '1';
    }();
    if (demoSplats) {
        br::demo_splats::RegisterBrDemoSplats();
        spdlog::info("Demo: record list provider demo.splats");
    }
    br::BrModuleHost moduleHost({ &statisticalSampling.Commands(), {} });
    br::render::CLodModuleHostScope clodModuleHostScope(&moduleHost);
    if (auto* interfaces = moduleHost.GetService<org::modules::IShaderInterfaceService>()) {
        // CLod finds its material interfaces (its transparent passes' shading among them) in the host's service once the host is
        // set (CLodShaderInterfaceService).
        br::render::RegisterBrCLodShaderInterfaces(*interfaces);
    }
    br::render::RegisterBrHairShaderInterfaces(moduleHost, br::shaderstore::SourceRoot() / "HairShaders",
        br::shaderstore::SourceRoot() / "shaders" / "host" / "hair");
    br::wind::RegisterBrWindShaderInterfaces(moduleHost, br::shaderstore::SourceRoot() / "WindShaders");
    // The example surface contributor (Plugins/ExampleContributor, OP8.4: analytic spheres written into the surface with a
    // material program, the coated variant storing records), opt-in: BR_DEMO_EXAMPLE_CONTRIBUTOR=1 adds its prefixes and view
    // interface (before anything compiles) and its pass; example.contributor switches it.
    const bool exampleContributor = [&] {
        const char* value = std::getenv("BR_DEMO_EXAMPLE_CONTRIBUTOR");
        return !demoPreprocess && value && value[0] == '1';
    }();
    // Its shaders (prefixes and view interface) in every launch and the preprocess (OP9.7: one prefix table), its pass only when
    // switched on.
    br::example_contributor::RegisterBrExampleContributorShaders(moduleHost, br::shaderstore::SourceRoot() / "ExampleContributorShaders",
        br::shaderstore::SourceRoot() / "shaders" / "host" / "example_contributor");
    if (exampleContributor) spdlog::info("Demo: example surface contributor");
    if (demoPreprocess) return RunDemoPreprocess(commandLine, exampleProvidersShaders, moduleHost);
    const auto hairRuntime = std::make_shared<org::hair::HairRuntime>();
    // CLod's transparent geometry (deep visibility or AVBOIT, clodTransparencyMode): BR_DEMO_CLOD_ALPHA=1 from the start, =0 never;
    // unset, on demand: added when the scene first has blended CLod geometry (Renderer::SetCLodAlphaOnDemand; Materials_Cutover.md
    // D141: without it blended objects draw nothing in raster).
    br::pipeline::DemoPipelineOptions demoPipelineOptions;
    const char* clodAlphaSwitch = std::getenv("BR_DEMO_CLOD_ALPHA");
    if (clodAlphaSwitch) demoPipelineOptions.clodAlpha = clodAlphaSwitch[0] == '1';
    // Opt-in: BR_DEMO_TERRAIN_RVT=1 adds terrain RVT, which CLod's Reyes passes need.
    if (const char* rvt = std::getenv("BR_DEMO_TERRAIN_RVT")) demoPipelineOptions.terrainRvt = rvt[0] == '1';
    // Opt-in: BR_DEMO_CLOD_VOXELS=1 draws CLod's voxels.
    if (const char* voxels = std::getenv("BR_DEMO_CLOD_VOXELS")) demoPipelineOptions.clodVoxels = voxels[0] == '1';
    auto pipelineRecipe = br::pipeline::MakeBasicRendererDemoPipeline(demoPipelineOptions);
    pipelineRecipe.AddExtension("Hair", [hairRuntime, &moduleHost] {
        return std::make_unique<br::render::BrHairExtension>(hairRuntime, &moduleHost, org::hair::HairExtensionDesc{});
    }, br::render::kVisibilityEpoch, br::render::MakeBrHairBindings());
    // Opt-in (stage 4 M0 of the hair plugin): BR_DEMO_PROCEDURAL_WIND="strength,gust[,x,y]" adds the ProceduralWind plugin
    // with that wind state (Skyrim-space direction; with no world cache its field is that direction everywhere), so that a
    // scenario can check that hair reads the wind foliage does (docs/hair.md, "Physical drag and media (M0)").
    if (const char* wind = std::getenv("BR_DEMO_PROCEDURAL_WIND")) {
        float strength = 0.35f, gust = 0.2f, x = 1.0f, y = 0.0f;
        std::sscanf(wind, "%f,%f,%f,%f", &strength, &gust, &x, &y);
        const auto windRuntime = br::wind::GetProceduralWindRuntime();
        windRuntime->SetWindState({ x, y, 0.0f }, strength, gust);
        pipelineRecipe.AddExtension("ProceduralWind", [windRuntime, &moduleHost] {
            return br::wind::MakeBrProceduralWindExtension(windRuntime, &moduleHost);
        }, br::render::kVisibilityEpoch, br::wind::MakeBrWindBindings());
        spdlog::info("Demo: ProceduralWind added (strength {}, gust {}, direction {} {}).", strength, gust, x, y);
    }
    // Opt-in: BR_DEMO_OIT_SAMPLE="x,y,z[,ringRadius]" adds the transparency module's sample provider (a ring of glass spheres
    // there, composited through AVBOIT beside CLod's transparent geometry). Needs CLod's transparent geometry (BR_DEMO_CLOD_ALPHA=1), which brings the
    // transparency module in.
    if (const char* sample = std::getenv("BR_DEMO_OIT_SAMPLE")) {
        OitSampleSpheresOptions sampleOptions;
        sampleOptions.host = &moduleHost;
        auto& params = sampleOptions.params;
        std::sscanf(sample, "%f,%f,%f,%f", &params.center[0], &params.center[1], &params.center[2], &params.ringRadius);
        pipelineRecipe.AddExtension("OitSampleSpheres", [sampleOptions]() mutable {
            sampleOptions.enabled = [mode = br::extensions::MakeSettingGetter<org::clod::CLodTransparencyMode>(org::clod::CLodTransparencyModeSettingName)] {
                return mode() == org::clod::CLodTransparencyMode::AVBOIT;
            };
            return std::make_unique<OitSampleSpheresExtension>(sampleOptions);
        }, br::render::kShadingEpoch, br::render::MakeBrOitBindings());
        spdlog::info("Demo: transparency sample spheres at {} {} {} (ring radius {}).", params.center[0], params.center[1],
            params.center[2], params.ringRadius);
    }
    if (exampleProviders) {
        br::example_providers::AddBrExampleProvidersExtensions(pipelineRecipe, &moduleHost, exampleProvidersShaders);
    }
    if (demoSplats) br::demo_splats::AddBrDemoSplatsExtensions(pipelineRecipe);
    if (exampleContributor) {
        std::string error;
        if (!br::example_contributor::AddBrExampleContributorExtension(pipelineRecipe, &moduleHost, &error))
            spdlog::error("Demo: the example surface contributor is not added: {}", error);
    }
    renderer.SetCLodAlphaOnDemand(clodAlphaSwitch == nullptr);
    renderer.Initialize(hwnd, x_res, y_res, std::move(pipelineRecipe));
    hairRuntime->Initialize(std::make_shared<br::render::BrHairSceneSource>(renderer), &moduleHost);
    spdlog::info("Renderer initialized.");
    // BR_DEMO_CLOD_TRANSPARENCY=<clodTransparencyMode index> picks the starting mode (default AVBOIT), so a run can start in a
    // mode instead of switching to it once the scene is loaded.
    org::clod::CLodTransparencyMode transparencyMode = org::clod::CLodTransparencyMode::AVBOIT;
    if (const char* mode = std::getenv("BR_DEMO_CLOD_TRANSPARENCY"); mode && mode[0] >= '0' && mode[0] <= '9')
        transparencyMode = static_cast<org::clod::CLodTransparencyMode>(mode[0] - '0');
    br::extensions::MakeSettingSetter<org::clod::CLodTransparencyMode>(org::clod::CLodTransparencyModeSettingName)(transparencyMode);
    spdlog::info("CLOD transparency mode: {}", static_cast<int>(transparencyMode));
    // BR_DEMO_CLOD_CULLING=<clodCullingBackend index> and BR_DEMO_CLOD_SW_RASTER=<clodSoftwareRasterMode index> pick the
    // starting culling backend and software raster mode (switching the backend once rendering trips a graph replacement).
    if (const char* culling = std::getenv("BR_DEMO_CLOD_CULLING"); culling && culling[0] >= '0' && culling[0] <= '9') {
        br::extensions::MakeSettingSetter<org::clod::CLodCullingBackend>(org::clod::CLodCullingBackendSettingName)(static_cast<org::clod::CLodCullingBackend>(culling[0] - '0'));
        spdlog::info("CLOD culling backend: {}", culling[0] - '0');
    }
    if (const char* sw = std::getenv("BR_DEMO_CLOD_SW_RASTER"); sw && sw[0] >= '0' && sw[0] <= '9') {
        br::extensions::MakeSettingSetter<org::clod::CLodSoftwareRasterMode>(org::clod::CLodSoftwareRasterModeSettingName)(static_cast<org::clod::CLodSoftwareRasterMode>(sw[0] - '0'));
        spdlog::info("CLOD software raster mode: {}", sw[0] - '0');
    }
    br::extensions::MakeSettingSetter<bool>("rememberCameraPose")(
        cameraState.rememberCameraPose);
    if (const char* outputTypeValue = std::getenv("SARP_DEBUG_OUTPUT_TYPE");
        outputTypeValue && outputTypeValue[0] != '\0') {
        char* end = nullptr;
        const auto parsed = std::strtoul(outputTypeValue, &end, 10);
        if (end != outputTypeValue && *end == '\0' && parsed < OutputTypeNames.size()) {
            br::extensions::MakeSettingSetter<unsigned int>("outputType")(
                static_cast<unsigned int>(parsed));
            spdlog::info("Debug output type selected from SARP_DEBUG_OUTPUT_TYPE: {}", parsed);
        }
    }
    if (vsmPageStateTest) {
        br::extensions::MakeSettingSetter<unsigned int>("outputType")(
            static_cast<unsigned int>(OutputType::VSM_PAGE_STATE));
    }
    if (vsmRerenderedTest) {
        br::extensions::MakeSettingSetter<unsigned int>("outputType")(
            static_cast<unsigned int>(OutputType::VSM_RERENDERED_THIS_FRAME));
    }
    if (clodStreamingStressTest) {
        br::extensions::MakeSettingSetter<uint32_t>(
            "clodStreamingCpuUploadBudgetRequests")(256u);
    }
    if (clodVsmCpuBenchmark) {
        spdlog::info(
            "CLOD VSM CPU benchmark armed: deterministic residency camera "
            "sweeps through frame 480 with graph rebuilds disabled.");
    }
    if (graphRebuildSmokeTest) {
        br::extensions::MakeSettingSetter<bool>("renderGraphCompileDumpEnabled")(true);
        ResetD3D12SmokeValidationMessages();
        if (clodStreamingStressTest) {
            spdlog::info("CLod streaming stress test armed: deterministic camera sweeps, teleports, and graph rebuilds through frame 1200.");
        }
        else if (pipelineReplacementSmokeTest) {
            spdlog::info("Pipeline replacement smoke test armed: bloom will toggle off/on/off at frames 120/240/360.");
        }
        else {
            spdlog::info("CLod graph-rebuild smoke test armed: occlusion culling will toggle off/on/off at frames 120/240/360.");
        }
    }
    renderer.SetInputMode(InputMode::wasd);
    std::unique_ptr<DemoStaticScene> staticScene;

    {
        org::BufferBase::ScopedBackingMutation startupSceneBackingMutation;

        // Loaded models' static parts stream through the static import runtime, like SARP does. Scenarios
        // (--script) place their models as dynamic renderables, which also rely on this runtime.
        renderer.SetCurrentScene(std::make_shared<Scene>());
        staticScene = std::make_unique<DemoStaticScene>();
        // Scene Explorer's Load Model adds to the running static scene. The menu calls it on this thread.
        SettingsManager::GetInstance().getSettingSetter<std::function<void(const std::string&)>>("loadModel")(
            [scene = staticScene.get()](const std::string& path) {
                for (const auto& model : ExpandDemoModelPath(path)) scene->AddModel(model, XMMatrixIdentity());
            });

        renderer.SetEnvironment("sky");

        XMFLOAT3 pos = XMFLOAT3(-3.0f, 5.0f, 1.0f);
        XMFLOAT3 lookAt = XMFLOAT3(-3.0f, 5.0f, -0.125f);
        XMFLOAT3 up = XMFLOAT3(0.0f, 1.0f, 0.0f);
        float fov = 80.0f * (XM_PI / 180.0f); // Converting degrees to radians
        float aspectRatio;
        float zNear = 0.1f;
        float zFar = 1000.0f;


        int clientWidth = x_res; // TODO
        int clientHeight = y_res; // TODO

        aspectRatio = static_cast<float>(clientWidth) / static_cast<float>(clientHeight);
        auto& scene = renderer.GetCurrentScene();
        if (cameraState.rememberCameraPose
            && cameraState.position
            && cameraState.rotation) {
            pos = *cameraState.position;
            const DirectX::XMVECTOR savedRotation =
                DirectX::XMLoadFloat4(&*cameraState.rotation);
            DirectX::XMStoreFloat3(
                &up,
                DirectX::XMVector3Rotate(
                    DirectX::XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f),
                    savedRotation));
            DirectX::XMFLOAT3 forward;
            DirectX::XMStoreFloat3(
                &forward,
                DirectX::XMVector3Rotate(
                    DirectX::XMVectorSet(0.0f, 0.0f, -1.0f, 0.0f),
                    savedRotation));
            lookAt = {
                pos.x + forward.x,
                pos.y + forward.y,
                pos.z + forward.z };
            spdlog::info(
                "Restoring demo camera pose from '{}'",
                DemoCameraStatePath);
        }
        scene->SetCamera(pos, lookAt, up, fov, aspectRatio, zNear, zFar);
    
        // The demo's sun. Scenarios run on top of it; BASICRENDERER_DEMO_DEFAULT_LIGHT=0 leaves it out, for scenarios that must
        // own all of the lighting (the material baselines' furnace, docs/scripting.md).
        if (const char* defaultLight = std::getenv("BASICRENDERER_DEMO_DEFAULT_LIGHT"); !defaultLight || std::string_view(defaultLight) != "0") {
            renderer.GetCurrentScene()->CreateDirectionalLightECS(L"light1", XMFLOAT3(1, 1, 1), 10.0, XMFLOAT3(-0.1, -0.5, -0.9));
        }
        //auto light3 = renderer.GetCurrentScene()->CreateSpotLightECS(L"light3", XMFLOAT3(0, 10, 3), XMFLOAT3(1, 1, 1), 2000.0, {0, -1, 0}, .5, .8);
        //auto light1 = renderer.GetCurrentScene()->CreatePointLightECS(L"light1", XMFLOAT3(0, 1, 3), XMFLOAT3(1, 1, 1), 100.0);
        // BASICRENDERER_DEMO_SHADOW_LIGHT=spot|point (or spot-unshadowed|point-unshadowed): a shadow-casting local light beside the camera, aimed where it looks,
        // for checking spot and point light virtual shadow maps.
        if (const char* demoShadowLight = std::getenv("BASICRENDERER_DEMO_SHADOW_LIGHT")) {
            const XMVECTOR eye = XMLoadFloat3(&pos);
            const XMVECTOR forward = XMVector3Normalize(XMVectorSubtract(XMLoadFloat3(&lookAt), eye));
            XMFLOAT3 lightPosition;
            XMStoreFloat3(&lightPosition, XMVectorAdd(eye, XMVectorSet(1.5f, 1.0f, 0.0f, 0.0f)));
            XMFLOAT3 lightDirection;
            XMStoreFloat3(&lightDirection, XMVector3Normalize(XMVectorAdd(forward, XMVectorSet(0.0f, -0.3f, 0.0f, 0.0f))));
            // BASICRENDERER_DEMO_SHADOW_LIGHT_POSE="x,y,z,dx,dy,dz" places it instead (a remembered camera pose is not
            // known here).
            if (const char* pose = std::getenv("BASICRENDERER_DEMO_SHADOW_LIGHT_POSE")) {
                float v[6] = {};
                if (std::sscanf(pose, "%f,%f,%f,%f,%f,%f", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) == 6) {
                    lightPosition = XMFLOAT3(v[0], v[1], v[2]);
                    XMStoreFloat3(&lightDirection, XMVector3Normalize(XMVectorSet(v[3], v[4], v[5], 0.0f)));
                }
            }
            if (std::string_view(demoShadowLight).starts_with("point")) {
                // "point-unshadowed": the same light without shadows, for comparison.
                renderer.GetCurrentScene()->CreatePointLightECS(L"demoShadowPoint", lightPosition, XMFLOAT3(1.0f, 0.8f, 0.6f), 3000.0f, 30.0f, 0.05f,
                    std::string_view(demoShadowLight) != "point-unshadowed");
            }
            else {
                // "spot-unshadowed": the same light without shadows, for comparison.
                renderer.GetCurrentScene()->CreateSpotLightECS(L"demoShadowSpot", lightPosition, XMFLOAT3(1.0f, 0.8f, 0.6f), 2000.0f,
                    lightDirection, 0.35f, 0.5f, 40.0f, 0.05f, std::string_view(demoShadowLight) != "spot-unshadowed");
            }
        }
    
        for (int i = 0; i < 0; i++) {
		    auto point = getRandomPointInVolume(-20, 20, -2, 0, -20, 20);
		    auto color = XMFLOAT3(randomFloat(0.0, 1.0), randomFloat(0.0, 1.0), randomFloat(0.0, 1.0));
            auto light1 = renderer.GetCurrentScene()->CreatePointLightECS(L"light"+std::to_wstring(i), XMFLOAT3(point.x, point.y, point.z), color, 3.0, 0.0f, 0.0f, false);
        }
    }

    // --no-scene-overlap: the scene update runs on this thread inside Update, not overlapped with the previous frame's
    // rendering, so a change reaches the very next frame. Switched after the first frames (the switch syncs the scene
    // bridge, which the first frame sets up).
    const bool noSceneOverlap = HasCommandLineOption(commandLine, "--no-scene-overlap");

    // The control commands, for the pipe and for scripts. The pipe also runs without a sampling configuration.
    statisticalSampling.RegisterControlCommands(renderer, hwnd);
    auto hairCommandRegistrations = org::hair::RegisterHairCommands(moduleHost, hairRuntime);
    const auto controlPipe = FindCommandLineValue(commandLine, "--sampling-control-pipe");
    if (controlPipe && !statisticalSampling.Enabled()) statisticalSampling.StartControlServer(*controlPipe);

#if BASICRENDERER_HAS_SCRIPTING
    // After scene setup: the scenario compiles in the background while the first frames render.
    DemoScriptRun scriptRun;
    scriptRun.Start(commandLine, hwnd, renderer, statisticalSampling.Commands(), controlPipe.has_value());
#endif

    MSG msg = {};
    unsigned int frameIndex = 0;
    uint64_t clodStressTelemetrySequence = 0;
    uint32_t clodStressResidentAtLastMove = 0;
    bool clodStressFailed = false;
    auto lastUpdateTime = std::chrono::system_clock::now();
    // --exit-after-seconds <n>: quit on its own, for scripted runs.
    std::optional<std::chrono::steady_clock::time_point> exitAt;
    if (const auto seconds = FindCommandLineValue(commandLine, "--exit-after-seconds"))
        exitAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(static_cast<int64_t>(std::stod(*seconds) * 1000.0));
    while (msg.message != WM_QUIT) {
        if (exitAt && std::chrono::steady_clock::now() >= *exitAt) {
            exitAt.reset();
            PostQuitMessage(0);
        }
        if (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
        }
        else {

            auto currentTime = std::chrono::system_clock::now();
            std::chrono::duration<float> elapsedSeconds = currentTime - lastUpdateTime;
            lastUpdateTime = currentTime;

            frameIndex += 1;
            if (vsmRetreatTest) {
                // Hold the initial close view long enough to populate its
                // clipmaps, then move straight backwards while continuing to
                // look at the same point. This deterministically exercises
                // the transition to cached coarser VSM pages.
                constexpr uint32_t kRetreatStartFrame = 180u;
                constexpr uint32_t kRetreatEndFrame = 540u;
                const float retreatT = std::clamp(
                    static_cast<float>(
                        static_cast<int64_t>(frameIndex) -
                        static_cast<int64_t>(kRetreatStartFrame)) /
                        static_cast<float>(
                            kRetreatEndFrame - kRetreatStartFrame),
                    0.0f,
                    1.0f);
                const XMFLOAT3 retreatPosition{
                    0.0f,
                    5.0f,
                    4.0f + retreatT * 36.0f};
                const XMFLOAT3 retreatTarget{0.0f, 5.0f, 0.0f};
                const XMFLOAT3 retreatUp{0.0f, 1.0f, 0.0f};
                const XMMATRIX retreatView = XMMatrixLookAtRH(
                    XMLoadFloat3(&retreatPosition),
                    XMLoadFloat3(&retreatTarget),
                    XMLoadFloat3(&retreatUp));
                const XMMATRIX retreatModel =
                    XMMatrixInverse(nullptr, retreatView);
                const XMVECTOR retreatRotation =
                    XMQuaternionNormalize(
                        XMQuaternionRotationMatrix(retreatModel));
                auto& retreatCamera =
                    renderer.GetCurrentScene()->GetPrimaryCamera();
                retreatCamera
                    .set<Components::Position>(
                        {retreatPosition.x,
                         retreatPosition.y,
                         retreatPosition.z})
                    .set<Components::Rotation>(retreatRotation)
                    .set<Components::Matrix>(retreatModel);
            }
            else if (vsmOrbitTest) {
                constexpr float kOrbitRadius = 8.0f;
                constexpr float kOrbitCenterY = 5.0f;
                // About one revolution every twelve seconds at 60 Hz. This
                // remains centered on the scene instead of eventually flying
                // beyond its geometry like a held movement key.
                const float angle =
                    static_cast<float>(frameIndex % 720u) *
                    (XM_2PI / 720.0f);
                const XMFLOAT3 orbitPosition{
                    std::cos(angle) * kOrbitRadius,
                    kOrbitCenterY + std::sin(angle * 2.0f) * 1.5f,
                    std::sin(angle) * kOrbitRadius};
                const XMFLOAT3 orbitTarget{
                    0.0f,
                    kOrbitCenterY,
                    0.0f};
                const XMFLOAT3 orbitUp{0.0f, 1.0f, 0.0f};
                const XMMATRIX orbitView = XMMatrixLookAtRH(
                    XMLoadFloat3(&orbitPosition),
                    XMLoadFloat3(&orbitTarget),
                    XMLoadFloat3(&orbitUp));
                const XMMATRIX orbitModel =
                    XMMatrixInverse(nullptr, orbitView);
                const XMVECTOR orbitRotation =
                    XMQuaternionNormalize(
                        XMQuaternionRotationMatrix(orbitModel));
                auto& orbitCamera =
                    renderer.GetCurrentScene()->GetPrimaryCamera();
                orbitCamera
                    .set<Components::Position>(
                        {orbitPosition.x,
                         orbitPosition.y,
                         orbitPosition.z})
                    .set<Components::Rotation>(orbitRotation)
                    .set<Components::Matrix>(orbitModel);
            }
            if (clodStreamingStressTest) {
                constexpr float kStressFov = 80.0f * (XM_PI / 180.0f);
                constexpr float kStressAspect = 16.0f / 9.0f;
                const uint32_t leg = frameIndex / 300u;
                const float phase = static_cast<float>((frameIndex / 30u) % 10u) / 10.0f;
                const float angle = phase * XM_2PI + static_cast<float>(leg) * 0.73f;
                const float radius = (leg & 1u) ? 12.0f : 4.0f;
                const XMFLOAT3 stressPosition{
                    2.0f + std::cos(angle) * radius,
                    5.0f + ((leg % 3u) == 2u ? 4.0f : 0.0f),
                    std::sin(angle) * radius};
                if (frameIndex == 1u || frameIndex % 30u == 0u) {
                    const XMFLOAT3 stressTarget{0.0f, 5.0f, 0.0f};
                    const XMFLOAT3 stressUp{0.0f, 1.0f, 0.0f};
                    const XMMATRIX stressView = XMMatrixLookAtRH(
                        XMLoadFloat3(&stressPosition),
                        XMLoadFloat3(&stressTarget),
                        XMLoadFloat3(&stressUp));
                    const XMMATRIX stressModel = XMMatrixInverse(nullptr, stressView);
                    const XMVECTOR stressRotation = XMQuaternionNormalize(
                        XMQuaternionRotationMatrix(stressModel));
                    auto& stressCamera =
                        renderer.GetCurrentScene()->GetPrimaryCamera();
                    auto stressCameraComponent =
                        stressCamera.get<Components::Camera>();
                    stressCameraComponent.fov = kStressFov;
                    stressCameraComponent.aspect = kStressAspect;
                    stressCameraComponent.zNear = 0.1f;
                    stressCameraComponent.zFar = 1000.0f;
                    stressCamera
                        .set<Components::Camera>(stressCameraComponent)
                        .set<Components::Position>(
                            {stressPosition.x,
                             stressPosition.y,
                             stressPosition.z})
                        .set<Components::Rotation>(stressRotation)
                        .set<Components::Matrix>(stressModel);
                }

                if (frameIndex % 120u == 0u) {
                    org::clod::CLodStreamingOperationStats stats{};
                    if (org::clod::TryReadCLodStreamingOperationStats(clodStressTelemetrySequence, stats)) {
                        spdlog::info(
                            "CLod stress telemetry frame={}: resident={} pendingCpu={} diskIo={} pendingCommit={} ready={} maxCommitAge={} streamedBytes={}",
                            frameIndex,
                            stats.residentGroups,
                            stats.pendingCpuRequests,
                            stats.diskIoRequests,
                            stats.pendingCommitGroups,
                            stats.readyCompletions,
                            stats.pendingCommitMaxAgeTicks,
                            stats.streamedBytesThisFrame);
                        if (stats.pendingCommitGroups != 0u && stats.pendingCommitMaxAgeTicks > 120u) {
                            clodStressFailed = true;
                            spdlog::error("CLod stress invariant failed: pending commit age {} exceeds 120 ticks", stats.pendingCommitMaxAgeTicks);
                        }
                        clodStressResidentAtLastMove = stats.residentGroups;
                    }
                }
            }
            else if (clodVsmCpuBenchmark) {
                // Follow a smooth, projection-preserving arc around the
                // normal demo view. Unlike the streaming stress test, this
                // never teleports the camera, forces an aspect ratio, or
                // places the camera near the scene origin.
                constexpr XMFLOAT3 benchmarkTarget{
                    100.0f,
                    5.0f,
                    0.0f};
                constexpr float benchmarkRadius = 65.0f;
                const float cycle =
                    static_cast<float>(frameIndex % 480u) / 480.0f;
                const float sweepAngle =
                    XM_PI + std::sin(cycle * XM_2PI) * 0.25f;
                const XMFLOAT3 benchmarkPosition{
                    benchmarkTarget.x +
                        std::cos(sweepAngle) * benchmarkRadius,
                    10.0f +
                        std::sin(cycle * XM_2PI * 2.0f) * 2.0f,
                    benchmarkTarget.z +
                        std::sin(sweepAngle) * benchmarkRadius};
                const XMFLOAT3 benchmarkUp{0.0f, 1.0f, 0.0f};
                const XMMATRIX benchmarkView = XMMatrixLookAtRH(
                    XMLoadFloat3(&benchmarkPosition),
                    XMLoadFloat3(&benchmarkTarget),
                    XMLoadFloat3(&benchmarkUp));
                const XMMATRIX benchmarkModel =
                    XMMatrixInverse(nullptr, benchmarkView);
                const XMVECTOR benchmarkRotation =
                    XMQuaternionNormalize(
                        XMQuaternionRotationMatrix(benchmarkModel));
                auto& benchmarkCamera =
                    renderer.GetCurrentScene()->GetPrimaryCamera();
                benchmarkCamera
                    .set<Components::Position>(
                        {benchmarkPosition.x,
                         benchmarkPosition.y,
                         benchmarkPosition.z})
                    .set<Components::Rotation>(benchmarkRotation)
                    .set<Components::Matrix>(benchmarkModel);
            }
            if (graphRebuildSmokeTest && frameIndex == 120) {
                if (pipelineReplacementSmokeTest) {
                    spdlog::info("Pipeline replacement smoke test: disabling bloom at frame {}.", frameIndex);
                    br::extensions::MakeSettingSetter<bool>("enableBloom")(false);
                }
                else {
                    spdlog::info("CLod graph-rebuild smoke test: disabling occlusion culling at frame {}.", frameIndex);
                    br::extensions::MakeSettingSetter<bool>("enableOcclusionCulling")(false);
                }
                if (clodStreamingStressTest) {
                    br::extensions::MakeSettingSetter<bool>("enableBloom")(false);
                }
            }
            if (graphRebuildSmokeTest && frameIndex == 240) {
                if (pipelineReplacementSmokeTest) {
                    spdlog::info("Pipeline replacement smoke test: enabling bloom at frame {}.", frameIndex);
                    br::extensions::MakeSettingSetter<bool>("enableBloom")(true);
                }
                else {
                    spdlog::info("CLod graph-rebuild smoke test: enabling occlusion culling at frame {}.", frameIndex);
                    br::extensions::MakeSettingSetter<bool>("enableOcclusionCulling")(true);
                }
                if (clodStreamingStressTest) {
                    br::extensions::MakeSettingSetter<bool>("enableBloom")(true);
                }
            }
            if (graphRebuildSmokeTest && frameIndex == 360) {
                if (pipelineReplacementSmokeTest) {
                    spdlog::info("Pipeline replacement smoke test: disabling bloom again at frame {}.", frameIndex);
                    br::extensions::MakeSettingSetter<bool>("enableBloom")(false);
                }
                else {
                    spdlog::info("CLod graph-rebuild smoke test: disabling occlusion culling again at frame {}.", frameIndex);
                    br::extensions::MakeSettingSetter<bool>("enableOcclusionCulling")(false);
                }
            }
            if (graphRebuildSmokeTest && !clodStreamingStressTest && frameIndex == 480) {
                spdlog::info("Graph-rebuild smoke test completed after {} frames; closing.", frameIndex);
                PostMessage(hwnd, WM_CLOSE, 0, 0);
            }
            if (clodStreamingStressTest && (frameIndex == 600 || frameIndex == 840)) {
                const bool enabled = frameIndex == 840;
                spdlog::info("CLod stress: graph rebuild at frame {} bloom={} occlusion={}", frameIndex, enabled, enabled);
                br::extensions::MakeSettingSetter<bool>("enableBloom")(enabled);
                br::extensions::MakeSettingSetter<bool>("enableOcclusionCulling")(enabled);
            }
            if (clodStreamingStressTest && frameIndex == 1200) {
                spdlog::info("CLod streaming stress test completed after {} frames; closing.", frameIndex);
                PostMessage(hwnd, WM_CLOSE, 0, 0);
            }
            if (clodVsmCpuBenchmark && frameIndex == 480) {
                spdlog::info(
                    "CLOD VSM CPU benchmark completed after {} frames; "
                    "closing.",
                    frameIndex);
                PostMessage(hwnd, WM_CLOSE, 0, 0);
            }
            if (clodStreamingCleanupTest && frameIndex == 180) {
                spdlog::info("CLod streaming cleanup test reached frame {} after graph replacement; closing.", frameIndex);
                PostMessage(hwnd, WM_CLOSE, 0, 0);
            }
            if (noSceneOverlap && frameIndex == 3) {
                renderer.SetSceneRenderOverlapEnabled(false);
                spdlog::info("--no-scene-overlap: scene updates run synchronously");
            }
            if (staticScene) staticScene->Tick(renderer, frameIndex);
            float frameSeconds = elapsedSeconds.count();
#if BASICRENDERER_HAS_SCRIPTING
            // --script-fixed-dt: the scenario and the renderer both advance by exactly this much per frame.
            if (const auto fixedDelta = scriptRun.FixedDeltaSeconds()) frameSeconds = static_cast<float>(*fixedDelta);
            scriptRun.Tick(frameIndex, frameSeconds);
#endif
            renderer.Update(frameSeconds);
            if (frameIndex % 100 == 0) {
                spdlog::info("FPS: {}", 1 / elapsedSeconds.count());
            }
            renderer.Render();
            statisticalSampling.AfterFrame(renderer, hwnd);
        }
    }

    const bool smokeValidationFailed = graphRebuildSmokeTest && D3D12SmokeValidationFailed();
    bool keepCameraState = true;
#if BASICRENDERER_HAS_SCRIPTING
    keepCameraState = !scriptRun.RanScenario();   // a scenario's camera is not the user's pose to remember
#endif
    if (const auto& scene = renderer.GetCurrentScene(); scene && keepCameraState) {
        SaveDemoCameraState(
            *scene,
            br::extensions::MakeSettingGetter<bool>("rememberCameraPose")());
    }
    // The static import runtime stops before the renderer whose services it uses.
    if (staticScene) {
        SettingsManager::GetInstance().getSettingSetter<std::function<void(const std::string&)>>("loadModel")(
            [](const std::string& path) { spdlog::warn("Load Model: the static scene has shut down; '{}' was not loaded", path); });
    }
    staticScene.reset();
#if BASICRENDERER_HAS_SCRIPTING
    scriptRun.Shutdown();
#endif
    hairCommandRegistrations.clear();
    hairRuntime->Shutdown();
    renderer.Cleanup();

    int exitCode = (smokeValidationFailed || clodStressFailed) ? 1 : 0;
    if (statisticalSampling.ExitCode() != 0) exitCode = statisticalSampling.ExitCode();
#if BASICRENDERER_HAS_SCRIPTING
    if (const auto scriptExitCode = scriptRun.ExitCode()) exitCode = *scriptExitCode;
#endif
    statisticalSampling.Close();
    return br::runtime::EndProcess(exitCode);
}

// Window callback procedure
LRESULT CALLBACK WndProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam) {

	const bool imguiHandled = renderer.HandleMenuInput(hWnd, message, wParam, lParam);
    const bool blockRendererInput = IsRendererInputMessage(message) && ShouldBlockRendererInputForImGui(message);

    if (IsRendererInputMessage(message) && !blockRendererInput && !g_rendererInputDisabled) {
        renderer.GetInputManager().ProcessInput(message, wParam, lParam);
    }

    if (imguiHandled) {
        return 0;
    }

    switch (message)
    {
    case WM_INPUT:
        //ProcessRawInput(lParam);
        break;
    case WM_SIZE:
        if (wParam != SIZE_MINIMIZED) {
            UINT newWidth = LOWORD(lParam);
            UINT newHeight = HIWORD(lParam);
            // Recorded only: the renderer resizes once a frame, for the latest size.
            if (renderer.IsInitialized()) {
                renderer.RequestOutputSize(newWidth, newHeight);
            }
        }
        break;
    case WM_DESTROY:
        PostQuitMessage(0);
        break;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (toupper(static_cast<int>(wParam)) == VK_ESCAPE) {
            PostQuitMessage(0);
        }
#if BASICRENDERER_HAS_SCRIPTING
        if (wParam == VK_F5) g_scriptReloadRequested = true;
#endif
        break;
    default:
        return DefWindowProc(hWnd, message, wParam, lParam);
    }
    return 0;
}
std::uint64_t DemoStatisticalSamplingRun::ElapsedMs() const
    {
        return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - m_startedAt).count());
    }

void DemoStatisticalSamplingRun::StartExperiment(std::string label, Renderer* renderer)
    {
        if (renderer) renderer->SetDeterministicSamplingMode(false);
        br::telemetry::nvperf::SetStreamingSuppressed(false);
        m_phase = Phase::Warmup;
        m_phaseFrames = 0;
        m_readyStableFrames = 0;
        m_readinessSignature.clear();
        m_renderGraphSampler = {};
        m_nextOrdinal = 1;
        m_samples.clear();
        m_summaries.clear();
        m_stoppingReason.clear();
        m_readinessDurationMs = 0;
        m_finished = false;
        m_finalized = false;
        m_exitCode = 0;
        m_startedAt = std::chrono::steady_clock::now();
        m_experimentId = m_database->BeginExperiment(*m_configuration);
        m_database->RecordDiagnostic(m_experimentId, "configuration_path", m_configurationPath.string());
        m_database->RecordDiagnostic(m_experimentId, "label", label);
        m_database->RecordDiagnostic(m_experimentId, "process_id", std::to_string(GetCurrentProcessId()));
        spdlog::info(
            "BasicRenderer sampling: experiment={} label='{}' waiting for {} stable frames; settling={} samples={}..{} pid={}",
            m_experimentId, label, m_configuration->readyFrames, m_configuration->settlingFrames,
            m_configuration->minimumSamples, m_configuration->maximumSamples, GetCurrentProcessId());
    }

const char* DemoStatisticalSamplingRun::PhaseName() const
    {
        switch (m_phase) {
        case Phase::Warmup: return "waiting_for_stability";
        case Phase::Settling: return "settling";
        case Phase::Capturing: return "capturing_nvperf";
        case Phase::RenderGraphSampling: return "sampling_render_graph";
        }
        return "unknown";
    }

// Script program bindings (material.program) and their providers (OP8.3): each compiles against the materials module's provider
// registry as of the call (::org::materials::Providers(), which the renderer fills with its host values and the modules' libraries),
// noting the names its link left unbound. A registration that adds one of them (example.providers {register: true}) recompiles
// and rebinds that material's program with its original arguments (ProviderDependents), on the registering thread.
struct ScriptProgramBindings {
    std::mutex mutex;
    ::org::materials::ProviderDependents dependents;
    std::map<uint64_t, nlohmann::json> args; // by material name hash
    std::atomic<uint64_t> rebinds{ 0 };
    uint64_t listener = 0;
};
ScriptProgramBindings& ScriptPrograms() {
    static ScriptProgramBindings bindings;
    return bindings;
}

#if BASICRENDERER_DEMO_HAS_MTLX
// The MaterialX libraries scripted documents load against: with the terrain module's libraries (its nodes and the land blend's
// bodies, OP9.4), so documents may use them. Read from the staged module folders, as the renderer reads the terrain's document
// (BrTerrain.cpp). Null when they do not load.
std::shared_ptr<const ::org::materials::mtlx::Libraries> DemoMtlxLibraries() {
    static const std::shared_ptr<const ::org::materials::mtlx::Libraries> libraries = [] {
        using ::org::materials::mtlx::Libraries;
        const std::filesystem::path materials = br::shaderstore::SourceRoot() / ::org::materials::kShaderPrefix;
        const std::filesystem::path terrain = br::shaderstore::SourceRoot() / org::terrain::kShaderPrefix;
        const std::vector<std::filesystem::path> terrainLibraries{ terrain / std::string(org::terrain::kProviderLibrary),
            terrain / std::string(org::terrain::kLandLibrary) };
        return Libraries::Load(Libraries::StagedLibraries(materials), Libraries::StagedOrgmlib(materials), terrainLibraries);
    }();
    return libraries;
}
#endif

nlohmann::json BindScriptProgram(Renderer& renderer, const nlohmann::json& args) {
#if BASICRENDERER_DEMO_HAS_MTLX
    const std::string material = args.value("material", std::string());
    const std::string file = args.value("file", std::string());
    const std::string name = args.value("name", std::string());
    if (material.empty() || file.empty()) throw std::runtime_error("material.program needs 'material' and 'file'");
    const std::shared_ptr<const ::org::materials::mtlx::Libraries> libraries = DemoMtlxLibraries();
    if (!libraries) throw std::runtime_error("material.program: cannot load the MaterialX libraries");
    // The module registry as of now: the renderer's host values and the modules' libraries. Before the renderer has registered
    // its own (its first content program does), the host's built-ins with what is there.
    std::shared_ptr<const org::materials::graph::ProviderRegistry> registry = ::org::materials::Providers().Snapshot();
    if (!registry || !registry->Find("Pworld")) {
        auto made = registry ? std::make_shared<org::materials::graph::ProviderRegistry>(*registry) : std::make_shared<org::materials::graph::ProviderRegistry>();
        org::materials::graph::RegisterHostProviders(*made);
        registry = std::move(made);
    }
    const org::materials::graph::ProviderRegistry& providers = *registry;
    const ::org::materials::mtlx::LoadResult loaded = ::org::materials::mtlx::LoadFile(*libraries, file);
    const ::org::materials::mtlx::LoadedMaterial* source = nullptr;
    for (const auto& candidate : loaded.materials) {
        if (name.empty() || candidate.name == name) {
            source = &candidate;
            break;
        }
    }
    const auto firstError = [](const std::vector<org::materials::graph::Diagnostic>& diagnostics) {
        for (const auto& d : diagnostics) {
            if (d.severity == org::materials::graph::Severity::Error) return d.nodeName + ": " + d.message;
        }
        return std::string();
    };
    if (!source) throw std::runtime_error("material.program: no material '" + name + "' in '" + file + "' " + firstError(loaded.diagnostics));
    // `quality`: the material's own tier (high, medium, low), over the document's (orgmquality) and the renderer's.
    org::materials::graph::MaterialGraph graph = source->graph;
    if (const std::string quality = args.value("quality", std::string()); !quality.empty()) graph.outputs.quality = quality;
    const org::materials::graph::CompileOptions& options = br::render::MaterialProgramPlainOptions();
    const org::materials::graph::CompileResult compiled = org::materials::graph::CompileMaterial(graph, providers, options);
    if (!compiled.Ok()) throw std::runtime_error("material.program: '" + source->name + "' does not compile: " + firstError(compiled.diagnostics));
    {
        // The names its link left unbound: a registration adding one rebinds the material with these arguments.
        auto& bindings = ScriptPrograms();
        std::scoped_lock lock(bindings.mutex);
        const uint64_t key = std::hash<std::string>{}(material);
        bindings.args[key] = args;
        bindings.dependents.Note(key, compiled.unboundNames);
        if (!bindings.listener) {
            bindings.listener = ::org::materials::Providers().Listen([&renderer](const std::vector<std::string>& names) {
                auto& b = ScriptPrograms();
                std::vector<nlohmann::json> again;
                {
                    std::scoped_lock relock(b.mutex);
                    for (const uint64_t invalidated : b.dependents.TakeInvalidated(names)) {
                        if (const auto it = b.args.find(invalidated); it != b.args.end()) again.push_back(it->second);
                    }
                }
                for (const auto& previous : again) {
                    try {
                        BindScriptProgram(renderer, previous);
                        b.rebinds.fetch_add(1);
                        spdlog::info("material.program: '{}' recompiled for newly registered providers", previous.value("material", std::string()));
                    } catch (const std::exception& e) {
                        spdlog::error("material.program: rebinding '{}' after a provider registration: {}", previous.value("material", std::string()), e.what());
                    }
                }
            });
        }
    }
    const auto fnv = [](std::string_view text) {
        uint32_t h = 0x811c9dc5u;
        for (const unsigned char c : text) h = (h ^ c) * 0x01000193u;
        return h;
    };
    // materials_program_host.hlsli's procedural texture (MaterialsCodegenGpuTests' TestTexel), at a coordinate the reference
    // has already addressed.
    const org::materials::graph::TexelFixture proceduralTexels = [fnv](const org::materials::graph::TextureQuery& q) -> std::optional<std::array<double, 4>> {
        const double k = [](double x) { return x - std::floor(x); }(static_cast<double>(static_cast<float>(fnv(q.file) % 997u + 1u) * 0.618034f));
        const double tau = 6.28318530718, a = q.uv[0] - std::floor(q.uv[0]), b = q.uv[1] - std::floor(q.uv[1]);
        return std::array<double, 4>{ 0.5 + 0.35 * std::sin(tau * (a + k)), 0.5 + 0.35 * std::cos(tau * (b + 0.5 * k)),
            0.5 + 0.3 * std::sin(tau * (a + b + 0.25 * k)), 0.6 + 0.3 * std::cos(tau * (a - b + k)) };
    };
    if (const std::string expect = args.value("expect", std::string()); !expect.empty()) {
        std::ofstream csv(expect, std::ios::trunc);
        csv << "u,v,header,closures,base_r,base_g,base_b,roughness,spec_r,spec_g,spec_b\n";
        const org::materials::graph::GeneratedProgram generated = org::materials::graph::GenerateProgramHlsl(*compiled.program, providers, br::render::MaterialProgramHlslOptions());
        const uint32_t kGrid = std::clamp(args.value("expect_grid", 64u), 2u, 256u);
        for (uint32_t j = 0; j < kGrid; ++j) {
            for (uint32_t i = 0; i < kGrid; ++i) {
                const double u = (i + 0.5) / kGrid, v = (j + 0.5) / kGrid;
                org::materials::graph::ReferenceInputs inputs;
                for (const auto& input : generated.inputs) {
                    if (input.type == org::materials::graph::BaseType::Vector2) inputs.sample.values[input.name] = org::materials::graph::Value::Vector2(u, v);
                }
                inputs.texels = proceduralTexels;
                const auto form = org::materials::graph::FitForm(*compiled.program, compiled.instance, providers, &org::materials::slab::BakedSlabTables(), inputs);
                if (!form) continue;
                org::materials::slab::RecordSurface surface;
                surface.form = org::materials::slab::ApplyFitPlan(org::materials::slab::BakedSlabTables(), *form, compiled.program->SurfaceFit().plan);
                surface.extras.assign(surface.form.closures.size(), {});
                const org::materials::slab::EncodedSurface e = org::materials::slab::EncodeSurface(surface);
                const auto half = [](uint16_t h) { return DirectX::PackedVector::XMConvertHalfToFloat(h); };
                csv << std::format("{},{},{},{},{},{},{},{},{},{},{}\n", u, v, e.header, surface.form.closures.size(),
                    e.guide.baseColorOpacity[0], e.guide.baseColorOpacity[1], e.guide.baseColorOpacity[2], half(e.guide.normalRoughness[3]),
                    e.guide.specularAo[0], e.guide.specularAo[1], e.guide.specularAo[2]);
            }
        }
        spdlog::info("material.program: CPU reference of '{}' written to '{}'", source->name, expect);
    }
    br::render::MaterialProgramBinding binding;
    binding.material = material;
    binding.program = compiled.program;
    binding.instance = compiled.instance;
    binding.source = org::materials::graph::GenerateProgramHlsl(*compiled.program, providers, br::render::MaterialProgramHlslOptions());
    if (!binding.source.ok) throw std::runtime_error("material.program: no HLSL for '" + source->name + "'");
    // Known usage (OP9.7): the document's graph, compiled with default options ("plain"), so the demo's preprocess compiles it.
    binding.rayThrough = org::materials::graph::DeriveRayThrough(graph, providers);
    binding.sourceGraph = std::make_shared<const org::materials::graph::MaterialGraph>(std::move(graph));
    binding.compileOptions = "plain";
    // The displacement's bound is the program's own, from its slice over the instance's values (ProgramRuntime::DisplacementBound):
    // no argument.
    // Coverage of classes 1 and 2 is baked here, before the bind (OP6.2b): the binding's textures are the procedural ones, which
    // the alpha tests cannot read and the reference reads through their CPU twin. `mask_size` (default 256) squared texels.
    if (compiled.program->alphaMode == org::materials::graph::AlphaMode::Mask &&
        (compiled.program->coverage.cls == org::materials::graph::CoverageClass::Canonical ||
            compiled.program->coverage.cls == org::materials::graph::CoverageClass::Bakeable)) {
        const uint32_t size = std::clamp(args.value("mask_size", 256u), 4u, 4096u);
        const auto start = std::chrono::steady_clock::now();
        auto mask = std::make_shared<org::materials::graph::CoverageMask>(
            org::materials::graph::BakeCoverageMask(*compiled.program, compiled.instance, providers, proceduralTexels, { size, size }));
        if (!mask->ok) {
            // A uniform coverage reads no texture: its row is the whole test, beside a texel nothing samples.
            org::materials::graph::CoverageRow row = org::materials::graph::DeriveCoverageRow(*compiled.program, compiled.instance, providers);
            if (row.exact && row.reads.empty()) {
                mask->ok = true;
                mask->width = mask->height = 1u;
                mask->texels.assign(1u, 255u);
                mask->row = std::move(row);
            }
        }
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        if (mask->ok) spdlog::info("material.program: '{}' coverage baked into a {}x{} mask ({}) in {:.1f} ms", source->name, mask->width, mask->height, mask->wrap ? "wrap" : "clamp", ms);
        else spdlog::error("material.program: '{}' coverage does not bake: {}", source->name, mask->reason);
        // `mask_out`: the mask as a binary PGM, row 0 at v = 0.
        if (const std::string out = args.value("mask_out", std::string()); !out.empty() && mask->ok) {
            std::ofstream pgm(out, std::ios::binary | std::ios::trunc);
            pgm << "P5\n" << mask->width << " " << mask->height << "\n255\n";
            pgm.write(reinterpret_cast<const char*>(mask->texels.data()), static_cast<std::streamsize>(mask->texels.size()));
        }
        binding.coverageMask = std::move(mask);
    }
    const std::string program = source->name;
    renderer.BindMaterialProgram(std::move(binding), [material, program](std::string error) {
        if (error.empty()) spdlog::info("material.program: '{}' bound to '{}'", program, material);
        else spdlog::error("material.program: '{}' on '{}': {}", program, material, error);
    });
    return nlohmann::json{ { "posted", true }, { "material", material }, { "program", program } };
#else
    (void)renderer;
    (void)args;
    throw std::runtime_error("material.program needs a build with BASICRENDERER_WITH_MATERIALX");
#endif
}

void DemoStatisticalSamplingRun::RegisterControlCommands(Renderer& renderer, HWND hwnd)
    {
        // The demo's control commands (TESTING.md). The pipe and C# scenarios (ctx.Command) both reach them through m_commands.
        m_commands.Register("session.status", [this, &renderer, hwnd](const br::diagnostics::ControlRequest& request) {
            nlohmann::json response = nlohmann::json::object();
            response["pid"] = GetCurrentProcessId();
            response["profile_active"] = !m_finished;
            response["experiment_id"] = m_experimentId;
            response["pipeline_epoch"] = br::diagnostics::GetPipelineEpoch();
            return response;
        });
        m_commands.Register("shadercache.stats", [this, &renderer, hwnd](const br::diagnostics::ControlRequest& request) {
            nlohmann::json response = nlohmann::json::object();
            // The shader store's batch summary and sizes.
            response["shader_store"] = nlohmann::json::parse(br::diagnostics::DescribeShaderStore());
            return response;
        });
        // Recompiles every pipeline from the shaders on disk (as the Reset input does); scripts use it for same-session shader A/Bs.
        m_commands.Register("shaders.reload", [&renderer](const br::diagnostics::ControlRequest&) {
            renderer.RequestShaderReload();
            return nlohmann::json{{"requested", true}};
        });
        // material.set {name, base_color: [r, g, b]}: sets the base colour of every material in use with that name, through its
        // rows only; no pipeline, compile-flags slot or raster bucket is created (Slab_Implementation_Plan.md P1.7). The edit is
        // posted to the material acceptance domain, which logs how many materials it changed.
        m_commands.Register("material.set", [&renderer](const br::diagnostics::ControlRequest& request) {
            const std::string name = request.args.value("name", std::string());
            if (name.empty()) throw std::runtime_error("material.set needs 'name'");
            const auto& value = request.args.at("base_color");
            if (!value.is_array() || value.size() != 3) throw std::runtime_error("material.set 'base_color' must be [r, g, b]");
            const DirectX::XMFLOAT3 color{ value[0].get<float>(), value[1].get<float>(), value[2].get<float>() };
            renderer.EditMaterialBaseColor(name, color, [name](std::size_t edited) {
                spdlog::info("material.set: base colour of {} material(s) named '{}' changed", edited, name);
            });
            return nlohmann::json{ { "posted", true }, { "name", name } };
        });
        // demo.terrain {name, textures, size, height, displacement}: the demo's terrain fixture (docs/material/
        // Materials_Overhaul_Plan.md OP7.3; Materials_Overhaul_Storage.md "Blended-terrain scene"). A heightfield of rolling
        // hills, `size` (default 8) units square about the origin in 2x2 terrain regions, with four layers whose weights are
        // bilinear over the field (every pixel blends all four), published through the renderer's terrain API
        // (SceneAssetRequestService::PublishTerrain) and drawn by a terrain material (MaterialSourceFamily::SarpTerrain), as a host
        // with a landscape does. Layers: a green and a grey flat colour (the grey a rougher PBR layer), and two that sample
        // `textures`/coat_checker.png at different scales (their height `textures`/bumps_height.png) when `textures` (a
        // directory) is given. `displacement` > 0 asks for
        // geometric (Reyes) displacement of that scale. The entity is named `name` (default "terrain"); it is created at the
        // next scene mutation point. `flat`: every layer the same grey, no textures (the scenario's lighting reference: the
        // image the layers divide by). `update`: republishes the terrain rows only (the heightfield and its material stay).
        // `tint`: the heightfield's vertex colour varies over the field (white otherwise), and the base surface lattice carries
        // the same colours (OP7.6b, R4: the terrain overlay source's vertex colour), so a composed band takes the terrain's tint.
        m_commands.Register("demo.terrain", [&renderer](const br::diagnostics::ControlRequest& request) {
            const std::string name = request.args.value("name", std::string("terrain"));
            const std::string textures = request.args.value("textures", std::string());
            const float size = request.args.value("size", 8.0f);
            const float heightScale = request.args.value("height", 0.35f);
            const float displacement = request.args.value("displacement", 0.0f);
            const bool flat = request.args.value("flat", false);
            const bool update = request.args.value("update", false);
            const bool tint = request.args.value("tint", false);
            if (!(size > 0.0f)) throw std::runtime_error("demo.terrain: 'size' must be positive");
            auto* subscription = new br::render::SceneMutationSubscription();
            *subscription = renderer.AddSceneMutationHook([&renderer, subscription, name, textures, size, heightScale, displacement, flat, update, tint](Scene& scene) {
                const auto finish = [subscription]() { subscription->Reset(); delete subscription; };
                auto* assets = renderer.GetSceneIngestionServices().sceneAssetRequests;
                if (!assets || !assets->CanPublishTerrain()) {
                    spdlog::error("demo.terrain: the renderer's terrain service is unavailable");
                    finish();
                    return;
                }
                // The material rows: four layers, 2x2 regions of half the field each, every region naming all four layers, and
                // the weights on each region's 17x17 lattice with a one-sample gutter (19x19 bytes per layer, four to a word).
                constexpr int kRegionsPerSide = 2;
                constexpr std::uint32_t kLayers = 4u;
                constexpr std::uint32_t kSide = 19u;
                constexpr std::uint32_t kWordsPerLayer = (kSide * kSide + 3u) / 4u;
                TerrainMaterialDesc terrain{};
                terrain.regionSizeWorld = size / static_cast<float>(kRegionsPerSide);
                terrain.layers.resize(kLayers);
                terrain.layers[0].fallbackColor = { 0.16f, 0.32f, 0.10f, 1.0f };
                terrain.layers[1].fallbackColor = { 0.42f, 0.30f, 0.20f, 1.0f };
                terrain.layers[2].fallbackColor = { 0.45f, 0.45f, 0.47f, 1.0f };
                terrain.layers[2].flags = TERRAIN_LAYER_FLAG_PBR;
                terrain.layers[2].roughnessScale = 0.6f;
                terrain.layers[3].fallbackColor = { 0.76f, 0.66f, 0.42f, 1.0f };
                for (auto& layer : terrain.layers) layer.uvScale = 1.0f;
                terrain.layers[3].uvScale = 0.5f;
                if (flat) {
                    for (auto& layer : terrain.layers) {
                        layer.fallbackColor = { 0.4f, 0.4f, 0.4f, 1.0f };
                        layer.flags = 0u;
                        layer.roughnessScale = 1.0f;
                    }
                } else if (!textures.empty()) {
                    const auto checker = std::filesystem::path(textures) / "coat_checker.png";
                    if (std::filesystem::exists(checker)) {
                        // Material textures (a mip chain, streamed) under a wrapping sampler, as a host's layer textures are.
                        rhi::SamplerDesc wrap{};
                        wrap.minFilter = rhi::Filter::Linear;
                        wrap.magFilter = rhi::Filter::Linear;
                        wrap.mipFilter = rhi::MipFilter::Linear;
                        wrap.addressU = wrap.addressV = wrap.addressW = rhi::AddressMode::Wrap;
                        wrap.maxLod = (std::numeric_limits<float>::max)();
                        wrap.maxAnisotropy = 16;
                        const auto sampler = org::Sampler::CreateSampler(wrap);
                        br::textures::TextureRequest texture{};
                        texture.source = br::textures::MakeFileTextureSource(checker);
                        texture.processing = MakeMaterialTextureProcessingSettings(TextureSemantic::BaseColor, true);
                        texture.preferSRGB = true;
                        texture.sampler = sampler;
                        texture.debugName = "demo.terrain checker";
                        terrain.layers[1].diffuse = br::textures::RequestTexture(texture);
                        terrain.layers[3].diffuse = terrain.layers[1].diffuse;
                        // The textured layers' height (what a geometric displacement reads): the fixtures' bump field.
                        const auto bumps = std::filesystem::path(textures) / "bumps_height.png";
                        if (std::filesystem::exists(bumps)) {
                            br::textures::TextureRequest height{};
                            height.source = br::textures::MakeFileTextureSource(bumps);
                            height.processing = MakeMaterialTextureProcessingSettings(TextureSemantic::Height, false);
                            height.sampler = sampler;
                            height.debugName = "demo.terrain height";
                            terrain.layers[1].height = br::textures::RequestTexture(height);
                            terrain.layers[3].height = terrain.layers[1].height;
                        }
                    } else {
                        spdlog::warn("demo.terrain: no '{}'; the layers keep their flat colours", checker.string());
                    }
                }
                const float half = 0.5f * size;
                // The vertex colour (linear) at world (x, z): white, or the `tint` pattern.
                const auto vertexColor = [tint](float x, float z) {
                    if (!tint) return std::array<float, 3>{ 1.0f, 1.0f, 1.0f };
                    return std::array<float, 3>{ 0.75f + 0.25f * std::sin(1.3f * x), 0.8f + 0.2f * std::cos(0.9f * z), 0.6f + 0.4f * std::sin(0.7f * (x + z)) };
                };
                // Terrain XY is world (x, -z) (terrainCommon.hlsli TerrainXYFromWorldPosition); the field's weights are bilinear
                // in (u, v) = terrain XY over the field.
                const auto weights = [half, size](float tx, float ty) {
                    const float u = std::clamp((tx + half) / size, 0.0f, 1.0f);
                    const float v = std::clamp((ty + half) / size, 0.0f, 1.0f);
                    return std::array<float, kLayers>{ (1.0f - u) * (1.0f - v), u * (1.0f - v), (1.0f - u) * v, u * v };
                };
                for (int ry = -kRegionsPerSide / 2; ry < kRegionsPerSide / 2; ++ry) {
                    for (int rx = -kRegionsPerSide / 2; rx < kRegionsPerSide / 2; ++rx) {
                        TerrainRegionDesc region{};
                        region.regionX = rx;
                        region.regionY = ry;
                        region.layerRefStart = static_cast<std::uint32_t>(terrain.layerRefs.size());
                        region.layerRefCount = kLayers;
                        region.weightBlockStart = static_cast<std::uint32_t>(terrain.weightBlocks.size());
                        region.weightSampleSide = kSide;
                        for (std::uint32_t layer = 0; layer < kLayers; ++layer) terrain.layerRefs.push_back({ layer });
                        terrain.weightBlocks.resize(terrain.weightBlocks.size() + kLayers * kWordsPerLayer, 0u);
                        for (std::uint32_t sy = 0; sy < kSide; ++sy) {
                            for (std::uint32_t sx = 0; sx < kSide; ++sx) {
                                const float tx = (static_cast<float>(rx) + (static_cast<float>(sx) - 1.0f) / 16.0f) * terrain.regionSizeWorld;
                                const float ty = (static_cast<float>(ry) + (static_cast<float>(sy) - 1.0f) / 16.0f) * terrain.regionSizeWorld;
                                const auto w = weights(tx, ty);
                                const std::size_t sample = static_cast<std::size_t>(sy) * kSide + sx;
                                for (std::uint32_t layer = 0; layer < kLayers; ++layer) {
                                    const auto byte = static_cast<std::uint32_t>(std::lround(std::clamp(w[layer], 0.0f, 1.0f) * 255.0f));
                                    terrain.weightBlocks[region.weightBlockStart + layer * kWordsPerLayer + sample / 4u] |= byte << ((sample & 3u) * 8u);
                                }
                            }
                        }
                        // The region's base surface (OP7.4: the terrain overlay source's height): the heightfield below at the
                        // mesh's own spacing (64 cells per region at the default size), with a one-sample gutter; with `tint`,
                        // its vertex colours after the heights.
                        {
                            constexpr std::uint32_t kCells = 64u, kHeightSide = kCells + 3u;
                            const auto surface = [heightScale](float x, float z) {
                                return heightScale * (std::sin(0.9f * x) * std::cos(0.7f * z) + 0.4f * std::sin(2.3f * x + 1.1f * z));
                            };
                            region.surfaceHeightStart = static_cast<std::uint32_t>(terrain.weightBlocks.size()) + 1u;
                            terrain.weightBlocks.push_back(kHeightSide | (tint ? TERRAIN_SURFACE_FLAG_COLORS : 0u));
                            const auto latticeXZ = [&](std::uint32_t sx, std::uint32_t sy) {
                                const float tx = (static_cast<float>(rx) + (static_cast<float>(sx) - 1.0f) / kCells) * terrain.regionSizeWorld;
                                const float ty = (static_cast<float>(ry) + (static_cast<float>(sy) - 1.0f) / kCells) * terrain.regionSizeWorld;
                                return std::array<float, 2>{ tx, -ty };
                            };
                            for (std::uint32_t sy = 0; sy < kHeightSide; ++sy) {
                                for (std::uint32_t sx = 0; sx < kHeightSide; ++sx) {
                                    const auto [x, z] = latticeXZ(sx, sy);
                                    terrain.weightBlocks.push_back(std::bit_cast<std::uint32_t>(surface(x, z)));
                                }
                            }
                            for (std::uint32_t sy = 0; tint && sy < kHeightSide; ++sy) {
                                for (std::uint32_t sx = 0; sx < kHeightSide; ++sx) {
                                    const auto [x, z] = latticeXZ(sx, sy);
                                    const auto c = vertexColor(x, z);
                                    std::uint32_t word = 255u << 24u;
                                    for (std::uint32_t k = 0; k < 3u; ++k) {
                                        word |= static_cast<std::uint32_t>(std::lround(std::clamp(c[k], 0.0f, 1.0f) * 255.0f)) << (8u * k);
                                    }
                                    terrain.weightBlocks.push_back(word);
                                }
                            }
                        }
                        terrain.regions.push_back(region);
                    }
                }
                const std::uint32_t terrainSet = assets->PublishTerrain(terrain);
                if (update) {
                    spdlog::info("demo.terrain: terrain set {} republished ({})", terrainSet, flat ? "flat" : "layers");
                    finish();
                    return;
                }

                MaterialDescription description{};
                description.name = "Demo Terrain Material";
                description.diffuseColor = { 1.0f, 1.0f, 1.0f, 1.0f };
                description.roughness.factor = 0.9f;
                description.metallic.factor = 0.0f;
                if (displacement > 0.0f) {
                    description.enableGeometricDisplacement = true;
                    description.geometricDisplacementOptIn = true;
                    description.heightMapScale = displacement;
                    description.geometricDisplacementMin = -0.5f * displacement;
                    description.geometricDisplacementMax = 0.5f * displacement;
                }
                auto material = Material::CreateShared(description, MaterialSourceFamily::SarpTerrain);
                material->SetTerrainSetIndex(terrainSet, false);

                // The heightfield: positions, normals from the height's gradient, a UV over the field, the vertex colour.
                constexpr unsigned int vertexFlags = VertexFlags::VERTEX_NORMALS | VertexFlags::VERTEX_TEXCOORDS | VertexFlags::VERTEX_COLORS;
                constexpr std::uint32_t kQuads = 128u;
                const auto vertexSize = MeshVertexLayout::VertexSize(vertexFlags);
                const auto height = [heightScale](float x, float z) {
                    return heightScale * (std::sin(0.9f * x) * std::cos(0.7f * z) + 0.4f * std::sin(2.3f * x + 1.1f * z));
                };
                MeshIngestBuilder ingest(vertexSize, 0, vertexFlags);
                std::vector<MeshUvSetData> uvSets;
                uvSets.push_back(MeshUvSetData{ .name = "TEXCOORD_0" });
                ingest.ReserveVertices(static_cast<std::size_t>(kQuads + 1u) * (kQuads + 1u));
                for (std::uint32_t j = 0; j <= kQuads; ++j) {
                    for (std::uint32_t i = 0; i <= kQuads; ++i) {
                        const float u = static_cast<float>(i) / kQuads;
                        const float v = static_cast<float>(j) / kQuads;
                        const float x = -half + u * size;
                        const float z = -half + v * size;
                        constexpr float e = 1.0e-3f;
                        const DirectX::XMFLOAT3 position{ x, height(x, z), z };
                        DirectX::XMFLOAT3 normal{ -(height(x + e, z) - height(x - e, z)) / (2.0f * e), 1.0f, -(height(x, z + e) - height(x, z - e)) / (2.0f * e) };
                        DirectX::XMStoreFloat3(&normal, DirectX::XMVector3Normalize(DirectX::XMLoadFloat3(&normal)));
                        const DirectX::XMFLOAT2 uv{ u, v };
                        const auto tinted = vertexColor(x, z);
                        const DirectX::XMFLOAT4 color{ tinted[0], tinted[1], tinted[2], 1.0f };
                        std::array<std::byte, MeshVertexLayout::MaxVertexSize> bytes{};
                        std::memcpy(bytes.data() + MeshVertexLayout::PositionOffset, &position, sizeof(position));
                        std::memcpy(bytes.data() + MeshVertexLayout::NormalOffset, &normal, sizeof(normal));
                        std::memcpy(bytes.data() + MeshVertexLayout::TexcoordOffset(vertexFlags), &uv, sizeof(uv));
                        std::memcpy(bytes.data() + MeshVertexLayout::ColorOffset(vertexFlags), &color, sizeof(color));
                        ingest.AppendVertexBytes(bytes.data(), vertexSize);
                        uvSets.front().values.push_back(uv);
                    }
                }
                std::vector<std::uint32_t> indices;
                indices.reserve(static_cast<std::size_t>(kQuads) * kQuads * 6u);
                for (std::uint32_t j = 0; j < kQuads; ++j) {
                    for (std::uint32_t i = 0; i < kQuads; ++i) {
                        const std::uint32_t a = j * (kQuads + 1u) + i, b = a + 1u, c = a + kQuads + 1u, d = c + 1u;
                        // Counter-clockwise seen from above (+y), the winding the demo's glTF content has.
                        indices.insert(indices.end(), { a, c, b, b, c, d });
                    }
                }
                ingest.ReserveIndices(indices.size());
                ingest.AppendIndices(indices.data(), indices.size());
                ingest.SetAttributeSets(std::move(uvSets));
                // Its cluster hierarchy comes from the CLod cache, as a host's landscape does (a mesh draws from disk-backed pages).
                org::clod::CLodCacheLoader::MeshCacheIdentity identity{};
                identity.sourceIdentifier = std::format("demo-terrain://heightfield/v1/size/{}/height/{}/quads/{}{}", size, heightScale, kQuads, tint ? "/tint" : "");
                identity.primPath = "/Demo/Terrain";
                identity.subsetName = "heightfield";
                auto prebuilt = org::clod::CLodCacheLoader::TryLoadPrebuilt(identity);
                if (!prebuilt) {
                    org::clod::ClusterLODPrebuildArtifacts artifacts = ingest.BuildClusterLODArtifacts();
                    org::clod::ClusterLODPrebuiltData saved;
                    if (org::clod::CLodCacheLoader::SavePrebuiltLocked(identity, artifacts.prebuiltData, artifacts.cacheBuildData.AsPayload(), &saved)) {
                        prebuilt = org::clod::CLodCacheLoader::TryLoadPrebuilt(identity);
                        if (!prebuilt) prebuilt = std::move(saved);
                    }
                }
                auto mesh = prebuilt ? ingest.Build(material, std::move(prebuilt)) : nullptr;
                if (!mesh) {
                    spdlog::error("demo.terrain: the heightfield mesh did not build");
                    finish();
                    return;
                }
                scene.CreateRenderableEntityECS(std::vector<std::shared_ptr<Mesh>>{ mesh }, std::wstring(name.begin(), name.end()));
                spdlog::info("demo.terrain: '{}' created: terrain set {}, {} layers, {} regions of {} units, {} triangles{}", name, terrainSet,
                    terrain.layers.size(), terrain.regions.size(), terrain.regionSizeWorld, indices.size() / 3u,
                    displacement > 0.0f ? ", geometric displacement" : "");
                finish();
            });
            return nlohmann::json{ { "posted", true }, { "name", name } };
        });
        // material.program {material, file, name, expect, mask_size, mask_out}: compiles the MaterialX material `name` (default: the document's
        // first) of `file` and renders every material in use named `material` with it, through a program bin (docs/material/
        // Materials_Program_Bins.md). Textures the document names are procedural (the fixtures' placeholder files). The demo
        // loads MaterialX here because it is an importer; the renderer library never links it (OD14). `expect`: a CSV path the
        // CPU reference's stored surface is written to over an `expect_grid` (default 64) square grid of texture coordinates (header, guide texels), for
        // checking captured surface targets (Materials_Program_Bins.md, "Validation"). Class 1 or 2 coverage is baked here into a
        // `mask_size` (default 256) square mask before the bind (OP6.2b); `mask_out` writes it as a PGM.
        m_commands.Register("material.program", [&renderer](const br::diagnostics::ControlRequest& request) {
            return BindScriptProgram(renderer, request.args);
        });
        // material.programs: the content program table as of its last commit (Materials_Cutover.md stage 3a): programs, those retired
        // after going unused, the registry bins they hold, rows live and pending, instance rows and the free ones.
        // material.unbind {name}: unbinds the content programs of the materials named `name` ("*": all), as their retirement would
        // (the lifetime scenario's stand-in for a material leaving: the demo keeps a released model's materials registered).
        m_commands.Register("material.unbind", [&renderer](const br::diagnostics::ControlRequest& request) {
            const std::string name = request.args.value("name", std::string("*"));
            renderer.UnbindMaterialPrograms(name, [name](std::size_t unbound) {
                spdlog::info("material.unbind: {} material(s) named '{}' unbound", unbound, name);
            });
            return nlohmann::json{ { "posted", true }, { "name", name } };
        });
        // material.time {seconds | release:true}: holds the materials' time input (PerFrameCB.materialTimeSeconds) at `seconds`,
        // or lets it run again (Materials_Cutover.md stage 3d). Scenarios hold it so animated programs capture repeatably.
        m_commands.Register("material.time", [&renderer](const br::diagnostics::ControlRequest& request) {
            if (request.args.value("release", false)) {
                renderer.HoldMaterialTime(std::nullopt);
                return nlohmann::json{ { "held", false } };
            }
            if (!request.args.contains("seconds")) throw std::runtime_error("material.time needs 'seconds' or 'release'");
            const double seconds = request.args.at("seconds").get<double>();
            renderer.HoldMaterialTime(seconds);
            return nlohmann::json{ { "held", true }, { "seconds", seconds } };
        });
        // material.dynamic {name, slot, value:[up to 4 numbers] | clear:true}: sets (or clears) the per-frame record slot `slot`
        // ("material.<n>"; the prefix may be left out) of the materials named `name` ("*": all). A program reading a slot no
        // value sets reads its default. Integers take value[0] truncated; booleans value[0] != 0.
        m_commands.Register("material.dynamic", [&renderer](const br::diagnostics::ControlRequest& request) {
            const std::string name = request.args.value("name", std::string("*"));
            const std::string slot = request.args.value("slot", std::string());
            if (slot.empty()) throw std::runtime_error("material.dynamic needs 'slot'");
            std::optional<std::array<float, 4>> value;
            if (!request.args.value("clear", false)) {
                const auto& v = request.args.at("value");
                std::array<float, 4> f{};
                if (v.is_number()) f[0] = v.get<float>();
                else {
                    if (!v.is_array() || v.empty() || v.size() > 4) throw std::runtime_error("material.dynamic 'value' must be a number or 1-4 numbers");
                    for (std::size_t i = 0; i < v.size(); ++i) f[i] = v[i].get<float>();
                }
                value = f;
            }
            renderer.SetDynamicMaterialValue(name, slot, value, [name, slot](std::size_t set) {
                spdlog::info("material.dynamic: '{}' of {} material(s) named '{}' changed", slot, set, name);
            });
            return nlohmann::json{ { "posted", true }, { "name", name }, { "slot", slot } };
        });
        // material.instance {object | id, slot, value:[up to 4 numbers] | clear:true}: sets (or clears) the per-instance value `slot`
        // ("instance.<n>"; the prefix may be left out) of objects (Materials_Cutover.md stage 3d2). `object` names scene entities
        // (Components::Name, as a script's model name): each and its descendants that render take the value. `id` is a stable
        // scene id, or a list of them. A program reading a slot no value sets reads its default.
        m_commands.Register("material.instance", [&renderer](const br::diagnostics::ControlRequest& request) {
            const std::string slot = request.args.value("slot", std::string());
            if (slot.empty()) throw std::runtime_error("material.instance needs 'slot'");
            std::optional<std::array<float, 4>> value;
            if (!request.args.value("clear", false)) {
                const auto& v = request.args.at("value");
                std::array<float, 4> f{};
                if (v.is_number()) f[0] = v.get<float>();
                else {
                    if (!v.is_array() || v.empty() || v.size() > 4) throw std::runtime_error("material.instance 'value' must be a number or 1-4 numbers");
                    for (std::size_t i = 0; i < v.size(); ++i) f[i] = v[i].get<float>();
                }
                value = f;
            }
            const auto done = [slot](std::size_t set) { spdlog::info("material.instance: '{}' of {} object(s) changed", slot, set); };
            if (request.args.contains("id")) {
                const auto parse = [](const nlohmann::json& id) {
                    return id.is_string() ? std::stoull(id.get<std::string>(), nullptr, 0) : id.get<uint64_t>();
                };
                std::vector<uint64_t> ids;
                const auto& id = request.args.at("id");
                if (id.is_array()) for (const auto& each : id) ids.push_back(parse(each));
                else ids.push_back(parse(id));
                renderer.SetInstanceMaterialValue(std::move(ids), slot, value, done);
                return nlohmann::json{ { "posted", true }, { "slot", slot } };
            }
            const std::string object = request.args.value("object", std::string());
            if (object.empty()) throw std::runtime_error("material.instance needs 'object' or 'id'");
            // Names resolve at the next scene mutation point, where the scene is not being updated; the hook runs once and
            // removes itself. The subscription is not owned by the hook (a hook owning it would remove itself from the
            // renderer's list while the renderer destroys that list); one whose hook never runs is left behind.
            auto* subscription = new br::render::SceneMutationSubscription();
            *subscription = renderer.AddSceneMutationHook([&renderer, subscription, object, slot, value, done](Scene& scene) {
                std::vector<uint64_t> ids;
                std::function<void(flecs::entity)> collect = [&](flecs::entity entity) {
                    const auto* id = entity.try_get<Components::StableSceneID>();
                    if (id && entity.has<Components::MeshInstances>()) ids.push_back(id->value);
                    entity.children([&](flecs::entity child) { collect(child); });
                };
                scene.GetRoot().world().each([&](flecs::entity entity, const Components::Name& name) {
                    if (name.name == object) collect(entity);
                });
                std::sort(ids.begin(), ids.end());
                ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
                if (ids.empty()) spdlog::warn("material.instance: no rendered object named '{}'", object);
                else renderer.SetInstanceMaterialValue(std::move(ids), slot, value, done);
                subscription->Reset();
                delete subscription;
            });
            return nlohmann::json{ { "posted", true }, { "object", object }, { "slot", slot } };
        });
        // material.overlay {object | id, source, ramp, weight, offset, band, source_a, source_b | clear:true}: opts objects into an
        // overlay source (ORGMaterials/OverlaySources.h), or out (clear). `object` and `id` name objects as material.instance's do.
        // ramp "constant", "height" or "view_depth", with weight, offset and band (parameters[0]), light_at_source and smooth: the
        // mode of a source that uses overlayWeights.hlsli's ramps, as ours do. source_a, source_b: the source's own parameters[1]
        // and [2] (demo.ground: (height, roughness, sample normal > 0.5) and base colour; terrain: terrain_overlay_source.hlsli).
        // pick, relief: the record's flags (kOverlayFlagPick, kOverlayFlagRelief).
        m_commands.Register("material.overlay", [&renderer](const br::diagnostics::ControlRequest& request) {
            std::shared_ptr<::org::materials::OverlayBinding> binding;
            if (!request.args.value("clear", false)) {
                binding = std::make_shared<::org::materials::OverlayBinding>();
                binding->source = request.args.value("source", std::string("demo.ground"));
                if (!br::render::MaterialOverlaySources()->Find(binding->source))
                    throw std::runtime_error("material.overlay: no overlay source '" + binding->source + "'");
                using ::org::materials::OverlayRamp;
                const std::string ramp = request.args.value("ramp", std::string("constant"));
                if (ramp == "constant") binding->mode = static_cast<uint32_t>(OverlayRamp::Constant);
                else if (ramp == "height") binding->mode = static_cast<uint32_t>(OverlayRamp::Height);
                else if (ramp == "view_depth") binding->mode = static_cast<uint32_t>(OverlayRamp::ViewDepth);
                else throw std::runtime_error("material.overlay: ramp is 'constant', 'height' or 'view_depth'");
                if (request.args.value("light_at_source", false)) binding->mode |= ::org::materials::kOverlayRampLitAtSource;
                if (request.args.value("smooth", false)) binding->mode |= ::org::materials::kOverlayRampSmooth;
                if (request.args.value("pick", false)) binding->flags |= ::org::materials::kOverlayFlagPick;
                if (request.args.value("relief", false)) binding->flags |= ::org::materials::kOverlayFlagRelief;
                binding->parameters[0] = { request.args.value("weight", 1.0f), request.args.value("offset", 0.0f), request.args.value("band", 0.0f), 0.0f };
                const auto four = [&](const char* name, std::array<float, 4>& out) {
                    if (!request.args.contains(name)) return;
                    const auto& v = request.args.at(name);
                    if (!v.is_array() || v.empty() || v.size() > 4) throw std::runtime_error(std::string("material.overlay '") + name + "' must be 1-4 numbers");
                    for (std::size_t i = 0; i < v.size(); ++i) out[i] = v[i].get<float>();
                };
                four("source_a", binding->parameters[1]);
                four("source_b", binding->parameters[2]);
            }
            const std::string what = binding ? binding->source : std::string("(cleared)");
            const auto done = [what](std::size_t set) { spdlog::info("material.overlay: {} object(s) set to {}", set, what); };
            std::vector<uint64_t> wantedIds;
            if (request.args.contains("id")) {
                const auto parse = [](const nlohmann::json& id) {
                    return id.is_string() ? std::stoull(id.get<std::string>(), nullptr, 0) : id.get<uint64_t>();
                };
                const auto& id = request.args.at("id");
                if (id.is_array()) for (const auto& each : id) wantedIds.push_back(parse(each));
                else wantedIds.push_back(parse(id));
            }
            const std::string object = request.args.value("object", std::string());
            if (object.empty() && wantedIds.empty()) throw std::runtime_error("material.overlay needs 'object' or 'id'");
            // Objects resolve at the next scene mutation point, as material.instance's names do, with the materials their mesh
            // instances draw (OP7.6: those rows list their pixels for the compose pass).
            auto* subscription = new br::render::SceneMutationSubscription();
            *subscription = renderer.AddSceneMutationHook([&renderer, subscription, object, wantedIds, binding, done](Scene& scene) {
                std::map<uint64_t, std::vector<uint32_t>> objects;
                const auto add = [&](flecs::entity entity) {
                    const auto* id = entity.try_get<Components::StableSceneID>();
                    const auto* meshes = entity.try_get<Components::MeshInstances>();
                    if (!id || !meshes) return;
                    auto& materials = objects[id->value];
                    for (const auto& meshInstance : meshes->meshInstances) {
                        const auto material = meshInstance ? meshInstance->GetEffectiveMaterial() : nullptr;
                        if (!material) continue;
                        materials.push_back(material->GetMaterialID());
                        if (meshInstance->HasMaterialOverride()) continue;
                        for (const auto& slotMaterial : meshInstance->GetMesh()->GetMaterialPalette()) {
                            if (slotMaterial != material) materials.push_back(slotMaterial->GetMaterialID());
                        }
                    }
                };
                std::function<void(flecs::entity)> collect = [&](flecs::entity entity) {
                    add(entity);
                    entity.children([&](flecs::entity child) { collect(child); });
                };
                if (!object.empty()) {
                    scene.GetRoot().world().each([&](flecs::entity entity, const Components::Name& name) {
                        if (name.name == object) collect(entity);
                    });
                } else {
                    scene.GetRoot().world().each([&](flecs::entity entity, const Components::StableSceneID& id) {
                        if (std::find(wantedIds.begin(), wantedIds.end(), id.value) != wantedIds.end()) add(entity);
                    });
                }
                std::vector<std::pair<uint64_t, std::vector<uint32_t>>> list;
                for (auto& [id, materials] : objects) {
                    std::sort(materials.begin(), materials.end());
                    materials.erase(std::unique(materials.begin(), materials.end()), materials.end());
                    list.emplace_back(id, std::move(materials));
                }
                if (list.empty()) spdlog::warn("material.overlay: no rendered object named '{}'", object.empty() ? std::string("(by id)") : object);
                else renderer.SetInstanceMaterialOverlay(std::move(list), binding, done);
                subscription->Reset();
                delete subscription;
            });
            return nlohmann::json{ { "posted", true }, { "object", object }, { "source", what } };
        });
        m_commands.Register("material.programs", [](const br::diagnostics::ControlRequest&) {
            const auto stats = br::diagnostics::LastMaterialProgramStats();
            return nlohmann::json{ { "programs", stats.programs }, { "retired", stats.retiredPrograms }, { "bins", stats.binsHeld }, { "bin_end", stats.binEnd },
                { "live_rows", stats.liveRows }, { "pending_rows", stats.pendingRows }, { "instance_rows", stats.instanceRows },
                { "free_instance_rows", stats.freeInstanceRows }, { "geometry_variant_bins", stats.geometryVariantBins },
                { "displacement_live_rows", stats.displacementLiveRows }, { "displacement_dispatch", stats.displacementDispatch },
                { "forward_programs", stats.forwardPrograms }, { "forward_buckets", stats.forwardBuckets },
                { "forward_live_rows", stats.forwardLiveRows },
                { "ray_hit_programs", stats.rayHitPrograms }, { "ray_hit_live_rows", stats.rayHitLiveRows }, { "coverage_live_rows", stats.coverageLiveRows },
                { "key_live_rows", stats.keyLiveRows },
                // Named geometry streams (OP8.3): (material row, mesh) pairs reported for a stream the mesh lacks.
                { "missing_stream_pairs", stats.missingStreamPairs } };
        });
        // example.providers {register, wetness, phase}: the example material providers (OP8.3; BR_DEMO_EXAMPLE_PROVIDERS): `register`
        // registers their library now (mid-run: the script programs that named them unbound rebind), `wetness` switches the
        // wetness view's producer (off: the view reads its fallback), `phase` moves its pattern. Replies with the state and counts.
        m_commands.Register("example.providers", [](const br::diagnostics::ControlRequest& request) {
            auto& runtime = ::example_providers::GetRuntime();
            if (request.args.value("register", false)) {
                std::string error;
                if (!br::example_providers::RegisterBrExampleProviders(br::shaderstore::SourceRoot() / "ExampleProvidersShaders", &error))
                    throw std::runtime_error("example.providers: the library does not register: " + error);
            }
            if (request.args.contains("wetness")) runtime.wetness.store(request.args.value("wetness", true));
            if (request.args.contains("phase")) runtime.phase.store(request.args.value("phase", 0.0f));
            return nlohmann::json{ { "registered", br::example_providers::BrExampleProvidersRegistered() }, { "wetness", runtime.wetness.load() },
                { "phase", runtime.phase.load() }, { "frames", runtime.frames.load() }, { "available_frames", runtime.availableFrames.load() },
                { "script_rebinds", ScriptPrograms().rebinds.load() }, { "missing_stream_pairs", br::diagnostics::LastMaterialProgramStats().missingStreamPairs } };
        });
        // demo.splats {available, textures}: the record list provider demo.splats (OP9.2; BR_DEMO_SPLATS=1): `available` sets the
        // state's availability word (false: every read of the list is empty, count 0 and the defaults), `textures` ([paths], at most
        // 3; the first loads as sRGB colour, the others linear) the textures records name (record k: texture k % 4, 3 none). Replies
        // with the state; a script captures once uploaded_textures_ready == textures and uploaded_available == available.
        m_commands.Register("demo.splats", [](const br::diagnostics::ControlRequest& request) {
            namespace ds = br::demo_splats;
            if (!ds::BrDemoSplatsRegistered()) throw std::runtime_error("demo.splats: not registered (BR_DEMO_SPLATS=1)");
            if (request.args.contains("available")) ds::SetBrDemoSplatsAvailable(request.args.value("available", true));
            if (request.args.contains("textures")) {
                std::vector<std::filesystem::path> files;
                for (const auto& file : request.args["textures"]) files.emplace_back(file.get<std::string>());
                ds::SetBrDemoSplatsTextures(files);
            }
            const ds::BrDemoSplatsStatus s = ds::BrDemoSplatsState();
            return nlohmann::json{ { "registered", s.registered }, { "available", s.available },
                { "grid", { ds::kGridX, ds::kGridY } }, { "region", { ds::kRegionMin, ds::kRegionMin + ds::kRegionSize } },
                { "tiles", s.tiles }, { "empty_tiles", s.emptyTiles }, { "records", s.records }, { "stride_rows", s.strideRows },
                { "textures", s.textures }, { "textures_ready", s.texturesReady }, { "uploads", s.uploads },
                { "uploaded_available", s.uploadedAvailable }, { "uploaded_textures_ready", s.uploadedTexturesReady },
                { "texture_states", s.textureStates } };
        });
        // example.contributor {variant, spheres}: the example surface contributor (OP8.4; BR_DEMO_EXAMPLE_CONTRIBUTOR=1): `variant`
        // "plain", "coat" or "off" picks the program the pass runs (every variant's pipeline is declared with the pass), `spheres`
        // ([{center: [x, y, z], radius, tint: [r, g, b]}], at most 4) sets the geometry. Replies with the state, the variants'
        // programs and the pass's counts.
        m_commands.Register("example.contributor", [](const br::diagnostics::ControlRequest& request) {
            auto& runtime = ::example_contributor::GetRuntime();
            const auto variants = br::example_contributor::BrExampleContributorVariants();
            if (request.args.contains("variant")) {
                const std::string name = request.args.value("variant", std::string("off"));
                int index = -1;
                for (size_t i = 0; i < variants.size(); ++i)
                    if (variants[i].name == name) index = int(i);
                if (index < 0 && name != "off") throw std::runtime_error("example.contributor: no variant '" + name + "'");
                runtime.variant.store(index);
            }
            if (request.args.contains("spheres")) {
                std::vector<::example_contributor::Sphere> spheres;
                for (const auto& entry : request.args.at("spheres")) {
                    ::example_contributor::Sphere sphere;
                    const auto center = entry.value("center", std::vector<float>{ 0.0f, 0.0f, 0.0f });
                    const auto tint = entry.value("tint", std::vector<float>{ 1.0f, 1.0f, 1.0f });
                    if (center.size() != 3 || tint.size() != 3) throw std::runtime_error("example.contributor: center and tint take 3 values");
                    sphere.center = { center[0], center[1], center[2] };
                    sphere.tint = { tint[0], tint[1], tint[2] };
                    sphere.radius = entry.value("radius", 0.5f);
                    spheres.push_back(sphere);
                }
                if (spheres.size() > ::example_contributor::kMaxSpheres) throw std::runtime_error("example.contributor: at most 4 spheres");
                runtime.SetSpheres(std::move(spheres));
            }
            nlohmann::json programs = nlohmann::json::array();
            for (const auto& v : variants)
                programs.push_back({ { "name", v.name }, { "key", std::format("{:016x}", v.key) }, { "record_words", v.recordWords },
                    { "closures", v.closures } });
            const int variant = runtime.variant.load();
            return nlohmann::json{ { "added", !variants.empty() }, { "variant", variant >= 0 && size_t(variant) < variants.size() ? variants[size_t(variant)].name : std::string("off") },
                { "spheres", runtime.Spheres().size() }, { "programs", programs }, { "frames", runtime.frames.load() },
                { "drawn_frames", runtime.drawnFrames.load() } };
        });
        // The modules' publication service: posts, roots and, with BR_MODULE_PUBLICATION_VALIDATE=1, what the frames bound.
        m_commands.Register("module.publications", [](const br::diagnostics::ControlRequest&) {
            const auto current = br::diagnostics::CurrentModulePublicationStats();
            if (!current) throw std::runtime_error("module.publications: no publication service");
            const auto& stats = *current;
            return nlohmann::json{ { "families", stats.families }, { "groups", stats.groups }, { "posts", stats.posts },
                { "roots", stats.roots }, { "versions", stats.versions }, { "acknowledged", stats.acknowledged },
                { "validating", stats.validating }, { "frames_validated", stats.framesValidated },
                { "groups_validated", stats.groupsValidated }, { "posts_bound", stats.postsBound }, { "growths", stats.growths },
                { "mixed", stats.mixed }, { "resolver_mismatches", stats.resolverMismatches }, { "unchecked", stats.unchecked } };
        });
        m_commands.Register("surface.pick", [&renderer](const br::diagnostics::ControlRequest& request) {
            const uint32_t x = request.args.at("x").get<uint32_t>();
            const uint32_t y = request.args.at("y").get<uint32_t>();
            auto pending = renderer.StartCLodInspectionFrame([x, y](Renderer::CLodInspectionFrame&& frame) {
                const auto pick = br::diagnostics::PickCLodPixel(frame, x, y);
                std::string missing;
                for (const auto& name : frame.missingReadbacks) missing += " " + name;
                spdlog::info("surface.pick:{}\n{}", missing.empty() ? std::string() : " (missing:" + missing + ")", br::diagnostics::FormatCLodPixelPick(pick));
            });
            if (!pending) throw std::runtime_error("surface.pick: the frame has no CLod inspection inputs yet");
            return nlohmann::json{ { "posted", true }, { "x", x }, { "y", y } };
        });
        m_commands.Register("pso.list", [this, &renderer, hwnd](const br::diagnostics::ControlRequest& request) {
            nlohmann::json response = nlohmann::json::object();
            response["pipelines"] = nlohmann::json::array();
            for (const auto& pipeline : br::diagnostics::ListPipelines()) {
                response["pipelines"].push_back({
                    { "id", pipeline.id },
                    { "name", pipeline.displayName },
                    { "active_generation", pipeline.activeGeneration },
                    { "source_hash", pipeline.sourceHash },
                    { "bytecode_hash", pipeline.bytecodeHash },
                    { "label", pipeline.label },
                    { "compiling", pipeline.compiling }
                });
            }
            return response;
        });
        m_commands.Register("pso.recompile", [this, &renderer, hwnd](const br::diagnostics::ControlRequest& request) {
            nlohmann::json response = nlohmann::json::object();
            if (!m_finished) throw std::runtime_error("cannot recompile a pipeline while profiling is active");
            br::diagnostics::RecompileOptions options;
            options.label = request.args.value("label", "pipe-reload");
            if (const auto defines = request.args.find("defines");
                defines != request.args.end()) {
                if (!defines->is_object()) {
                    throw std::runtime_error("pso.recompile 'defines' must be an object");
                }
                for (const auto& [name, value] : defines->items()) {
                    if (!value.is_string()) {
                        throw std::runtime_error(
                            "pso.recompile define values must be strings");
                    }
                    options.defineOverrides.emplace(
                        std::wstring(name.begin(), name.end()),
                        std::wstring(value.get_ref<const std::string&>().begin(),
                                     value.get_ref<const std::string&>().end()));
                }
            }
            response["job_id"] = br::diagnostics::RequestRecompile(
                request.args.at("pipeline_id").get<std::string>(), std::move(options));
            return response;
        });
        m_commands.Register("pso.activate", [this, &renderer, hwnd](const br::diagnostics::ControlRequest& request) {
            nlohmann::json response = nlohmann::json::object();
            if (!m_finished) throw std::runtime_error("cannot activate a pipeline while profiling is active");
            response["job_id"] = br::diagnostics::RequestActivation(
                request.args.at("pipeline_id").get<std::string>(),
                request.args.at("generation").get<std::uint64_t>());
            return response;
        });
        m_commands.Register("capture.hdr", [this, &renderer, hwnd](const br::diagnostics::ControlRequest& request) {
            nlohmann::json response = nlohmann::json::object();
            response["job_id"] = m_hdrCaptures.Request(renderer, request.args);
            return response;
        });
        {
            const br::diagnostics::ControlCommandRegistry::Handler handler = [this, &renderer, hwnd](const br::diagnostics::ControlRequest& request) {
                nlohmann::json response = nlohmann::json::object();
                // The physical lens (SARP's docs/lens_simulation.md). lens.set takes mode, file, focus_m, focus_mode ("manual" or
                // "auto"), af_point ([x, y] NDC), af_region, af_speed, monochromatic, f_number, field_mode ("remap" or "physical")
                // and polynomial_degree. Focus is per frame; the rest builds off this thread, so lens.get's "state" says when it
                // is in use, and its "focus" has the autofocus state.
                response["lens"] = nlohmann::json::parse(renderer.HandleLensControl(std::string(request.command), request.args.dump()));
                return response;
            };
            m_commands.Register("lens.get", handler);
            m_commands.Register("lens.set", handler);
            m_commands.Register("lens.selftest", handler);
            m_commands.Register("lens.selftest.status", handler);
        }
        {
            const br::diagnostics::ControlCommandRegistry::Handler handler = [this, &renderer, hwnd](const br::diagnostics::ControlRequest& request) {
                nlohmann::json response = nlohmann::json::object();
                // The lens's ghost flares (SARP's docs/lens_simulation.md "Ghost flares"): lens.flare.get, lens.flare.set
                // {enabled, max_ghosts, grid, wavelengths, max_lights, intensity, test_source}, lens.flare.selftest and
                // lens.flare.selftest.status.
                response["flare"] = nlohmann::json::parse(renderer.HandleLensControl(std::string(request.command), request.args.dump()));
                return response;
            };
            m_commands.Register("lens.flare.get", handler);
            m_commands.Register("lens.flare.set", handler);
            m_commands.Register("lens.flare.selftest", handler);
            m_commands.Register("lens.flare.selftest.status", handler);
        }
        m_commands.Register("upscaler.get", [this, &renderer, hwnd](const br::diagnostics::ControlRequest& request) {
            nlohmann::json response = nlohmann::json::object();
            // What upscaler runs: "evaluated" is what the last frame's upscaling pass ran, "graph" the mode the graph
            // was built with, "setting" the upscalingMode setting. A path traced frame should say DLSS Ray
            // Reconstruction in all three unless pathTracingAccumulate is on.
            response["upscaler"] = nlohmann::json::parse(renderer.DescribeUpscaler());
            return response;
        });
        m_commands.Register("upscaler.set", [this, &renderer, hwnd](const br::diagnostics::ControlRequest& request) {
            nlohmann::json response = nlohmann::json::object();
            // The menu's upscaler settings, for repeated toggling in tests: "quality" 0 DLAA, 1 Quality, 2 Balanced,
            // 3 Performance, 4 Ultra Performance; "ray_reconstruction" true or false (DLSS otherwise). Each change sets
            // the upscaler up again and rebuilds the graph before the next frame.
            if (request.args.contains("quality")) {
                const uint32_t quality = request.args.at("quality").get<uint32_t>();
                if (quality > static_cast<uint32_t>(UpscaleQualityMode::UltraPerformance)) throw std::runtime_error("quality is 0-4");
                br::extensions::MakeSettingSetter<UpscaleQualityMode>("upscalingQualityMode")(static_cast<UpscaleQualityMode>(quality));
            }
            if (request.args.contains("ray_reconstruction")) {
                SettingsManager::GetInstance().getSettingSetter<UpscalingMode>("upscalingMode")(request.args.at("ray_reconstruction").get<bool>()
                    ? UpscalingMode::DLSSRayReconstruction : UpscalingMode::DLSS);
            }
            // "mode": "none", "fsr3", "dlss" or "dlss_rr" picks the upscaler outright ("none" renders at output resolution).
            if (request.args.contains("mode")) {
                const auto mode = request.args.at("mode").get<std::string>();
                UpscalingMode value;
                if (mode == "none") value = UpscalingMode::None;
                else if (mode == "fsr3") value = UpscalingMode::FSR3;
                else if (mode == "dlss") value = UpscalingMode::DLSS;
                else if (mode == "dlss_rr") value = UpscalingMode::DLSSRayReconstruction;
                else throw std::runtime_error("mode is none, fsr3, dlss or dlss_rr");
                SettingsManager::GetInstance().getSettingSetter<UpscalingMode>("upscalingMode")(value);
            }
            response["upscaler"] = nlohmann::json::parse(renderer.DescribeUpscaler());
            return response;
        });
        // settings.list, settings.get, settings.set: any setting by name (SettingsCommands.h).
        br::diagnostics::RegisterSettingsCommands(m_commands);
        m_commands.Register("renderer.deterministic", [&renderer](const br::diagnostics::ControlRequest& request) {
            // The deterministic capture mode (docs/determinism.md): {"enabled": true} holds frame time at zero (material time,
            // wind and animation stop), turns the camera jitter off, stops camera input and freezes texture streaming's
            // feedback; the statistical profiler uses the same mode while it samples. Pair it with capture.hdr's "at_frame".
            if (request.args.contains("enabled")) renderer.SetDeterministicSamplingMode(request.args.at("enabled").get<bool>());
            return nlohmann::json{ { "enabled", renderer.GetDeterministicSamplingMode() }, { "frame", renderer.GetTotalFramesRendered() } };
        });
        m_commands.Register("renderer.revisions", [&renderer](const br::diagnostics::ControlRequest&) {
            // Graph builds and the revisions behind them: for checking what a settings.set cost.
            return nlohmann::json::parse(renderer.DescribeGraphRevisions());
        });
        m_commands.Register("upscaler.simulate_failure", [this, &renderer, hwnd](const br::diagnostics::ControlRequest& request) {
            nlohmann::json response = nlohmann::json::object();
            // Debug: the next out_of_memory_frames DLSS evaluations act as if Streamline reported GPU memory pressure, and
            // the next settings_failures requests for Ray Reconstruction's optimal settings fail (the first right away,
            // through a reconfiguration). upscaler.get shows what happened.
            renderer.SimulateUpscalerFailures(request.args.value("out_of_memory_frames", 0u),
                request.args.value("settings_failures", 0u));
            response["upscaler"] = nlohmann::json::parse(renderer.DescribeUpscaler());
            return response;
        });
        m_commands.Register("camera.set", [this, &renderer, hwnd](const br::diagnostics::ControlRequest& request) {
            nlohmann::json response = nlohmann::json::object();
            // The primary camera's vertical field of view: a lens covers only its design field.
            auto& scene = renderer.GetCurrentScene();
            if (!scene) throw std::runtime_error("no scene");
            const auto* camera = scene->GetPrimaryCamera().try_get<Components::Camera>();
            if (!camera) throw std::runtime_error("no primary camera");
            if (request.args.contains("fov_deg")) {
                const float fovDegrees = request.args.at("fov_deg").get<float>();
                if (!(fovDegrees > 1.0f && fovDegrees < 170.0f)) throw std::runtime_error("camera.set 'fov_deg' must be in (1, 170)");
                scene->SetCameraProjection(fovDegrees * (XM_PI / 180.0f), camera->aspect, camera->zNear, camera->zFar);
                camera = scene->GetPrimaryCamera().try_get<Components::Camera>();
            }
            if (request.args.value("reset_history", false)) {
                scene->RequestHistoryReset();
                camera = scene->GetPrimaryCamera().try_get<Components::Camera>();
            }
            response["fov_deg"] = camera->fov * (180.0f / XM_PI);
            response["aspect"] = camera->aspect;
            return response;
        });
        // passes.timing {prefix, max_age}: the render graph's per-pass times whose names start with prefix (all without one),
        // GPU and CPU, as the menu's Pass Timings window shows them (moving averages, milliseconds). Passes whose last GPU
        // sample is more than max_age (30) read-backs old are left out: they no longer run.
        m_commands.Register("passes.timing", [&renderer](const br::diagnostics::ControlRequest& request) {
            const std::string prefix = request.args.value("prefix", std::string());
            const std::uint64_t maxAge = request.args.value("max_age", std::uint64_t(30));
            nlohmann::json passes = nlohmann::json::array();
            double gpuTotal = 0.0;
            const auto* graph = renderer.GetRenderGraph();
            const auto* statistics = graph ? graph->GetStatisticsService() : nullptr;
            if (statistics) {
                const auto snapshot = statistics->SnapshotPassStats();
                const std::uint64_t serial = statistics->GetFrameSerial();
                for (std::size_t i = 0; i < snapshot.names.size() && i < snapshot.stats.size(); ++i) {
                    if (!snapshot.names[i].starts_with(prefix)) continue;
                    const auto& stats = snapshot.stats[i];
                    if (stats.gpuSampleSerial == 0 || serial - stats.gpuSampleSerial > maxAge) continue;
                    gpuTotal += stats.gpuTimeEma;
                    passes.push_back({ { "name", snapshot.names[i] }, { "gpu_ms", stats.gpuTimeEma }, { "cpu_ms", stats.GetCpuTimeEma() } });
                }
            }
            return nlohmann::json{ { "passes", std::move(passes) }, { "gpu_ms", gpuTotal },
                { "frame_serial", statistics ? statistics->GetFrameSerial() : std::uint64_t(0) } };
        });
        m_commands.Register("job.status", [this, &renderer, hwnd](const br::diagnostics::ControlRequest& request) {
            nlohmann::json response = nlohmann::json::object();
            if (request.args.at("job_id").get<std::uint64_t>() >= DemoHdrCaptures::kFirstJobId) {
                const auto job = m_hdrCaptures.Status(request.args.at("job_id").get<std::uint64_t>());
                if (!job) throw std::runtime_error("unknown capture job");
                response["job"] = *job;
                return response;
            }
            const auto job = br::diagnostics::GetLiveJob(
                request.args.at("job_id").get<std::uint64_t>());
            if (!job) throw std::runtime_error("unknown pipeline job");
            const auto stateName = [](br::diagnostics::LiveJobState state) {
                switch (state) {
                case br::diagnostics::LiveJobState::Queued: return "queued";
                case br::diagnostics::LiveJobState::Compiling: return "compiling";
                case br::diagnostics::LiveJobState::ReadyToPublish: return "ready_to_publish";
                case br::diagnostics::LiveJobState::Published: return "published";
                case br::diagnostics::LiveJobState::Failed: return "failed";
                }
                return "unknown";
            };
            response["job"] = {
                { "id", job->id }, { "pipeline_id", job->pipelineId },
                { "state", stateName(job->state) }, { "generation", job->generation },
                { "error", job->error }
            };
            return response;
        });
        m_commands.Register("clod.phase2_expansion.get", [this, &renderer, hwnd](const br::diagnostics::ControlRequest& request) {
            nlohmann::json response = nlohmann::json::object();
            const uint32_t pass = request.args.value("pass", 1u);
            const char* settingName = pass == 2u
                ? org::clod::CLodPureComputeReplayExpansionFactorSettingName
                : org::clod::CLodPureComputePhase2ExpansionFactorSettingName;
            response["value"] = br::extensions::MakeSettingGetter<uint32_t>(settingName)();
            response["pass"] = pass == 2u ? 2u : 1u;
            return response;
        });
        m_commands.Register("clod.phase2_expansion.set", [this, &renderer, hwnd](const br::diagnostics::ControlRequest& request) {
            nlohmann::json response = nlohmann::json::object();
            if (!m_finished) throw std::runtime_error("cannot change traversal expansion while profiling is active");
            const uint32_t pass = request.args.value("pass", 1u);
            const char* settingName = pass == 2u
                ? org::clod::CLodPureComputeReplayExpansionFactorSettingName
                : org::clod::CLodPureComputePhase2ExpansionFactorSettingName;
            const uint32_t requested = request.args.at("value").get<uint32_t>();
            const uint32_t normalized = org::clod::CLodNormalizePureComputePhase2ExpansionFactor(requested);
            br::extensions::MakeSettingSetter<uint32_t>(settingName)(normalized);
            response["value"] = normalized;
            response["pass"] = pass == 2u ? 2u : 1u;
            return response;
        });
        m_commands.Register("clod.mode.get", [this, &renderer, hwnd](const br::diagnostics::ControlRequest& request) {
            nlohmann::json response = nlohmann::json::object();
            const auto culling =
                br::extensions::MakeSettingGetter<org::clod::CLodCullingBackend>(org::clod::CLodCullingBackendSettingName)();
            const auto softwareRaster =
                br::extensions::MakeSettingGetter<org::clod::CLodSoftwareRasterMode>(org::clod::CLodSoftwareRasterModeSettingName)();
            response["culling"] =
                culling == org::clod::CLodCullingBackend::WorkGraph ? "work_graph" : "pure_compute";
            response["software_raster"] =
                softwareRaster == org::clod::CLodSoftwareRasterMode::WorkGraph ? "work_graph" :
                softwareRaster == org::clod::CLodSoftwareRasterMode::Compute ? "compute" : "disabled";
            response["rigid_only"] =
                br::extensions::MakeSettingGetter<bool>(org::clod::CLodWorkGraphRigidOnlySettingName)();
            return response;
        });
        m_commands.Register("clod.mode.set", [this, &renderer, hwnd](const br::diagnostics::ControlRequest& request) {
            nlohmann::json response = nlohmann::json::object();
            if (!m_finished) throw std::runtime_error("cannot change CLOD mode while profiling is active");
            const std::string cullingName = request.args.at("culling").get<std::string>();
            const std::string softwareRasterName =
                request.args.at("software_raster").get<std::string>();
            const org::clod::CLodCullingBackend culling =
                cullingName == "work_graph" ? org::clod::CLodCullingBackend::WorkGraph :
                cullingName == "pure_compute" ? org::clod::CLodCullingBackend::PureCompute :
                throw std::runtime_error("culling must be 'pure_compute' or 'work_graph'");
            const org::clod::CLodSoftwareRasterMode softwareRaster =
                softwareRasterName == "work_graph" ? org::clod::CLodSoftwareRasterMode::WorkGraph :
                softwareRasterName == "compute" ? org::clod::CLodSoftwareRasterMode::Compute :
                softwareRasterName == "disabled" ? org::clod::CLodSoftwareRasterMode::Disabled :
                throw std::runtime_error(
                    "software_raster must be 'disabled', 'compute', or 'work_graph'");
            br::extensions::MakeSettingSetter<org::clod::CLodCullingBackend>(org::clod::CLodCullingBackendSettingName)(culling);
            br::extensions::MakeSettingSetter<org::clod::CLodSoftwareRasterMode>(org::clod::CLodSoftwareRasterModeSettingName)(
                softwareRaster);
            if (request.args.contains("rigid_only")) {
                br::extensions::MakeSettingSetter<bool>(org::clod::CLodWorkGraphRigidOnlySettingName)(
                    request.args.at("rigid_only").get<bool>());
            }
            response["culling"] = cullingName;
            response["software_raster"] = softwareRasterName;
            response["rigid_only"] =
                br::extensions::MakeSettingGetter<bool>(org::clod::CLodWorkGraphRigidOnlySettingName)();
            return response;
        });
        {
            const br::diagnostics::ControlCommandRegistry::Handler handler = [this, &renderer, hwnd](const br::diagnostics::ControlRequest& request) {
                nlohmann::json response = nlohmann::json::object();
                // The menu's switch, for switching at runtime without it. It takes effect at the next frame.
                if (request.command == "pathtracing.set") {
                    if (!m_finished) throw std::runtime_error("cannot switch path tracing while profiling is active");
                    if (request.args.contains("enabled")) {
                        br::extensions::MakeSettingSetter<bool>("enablePathTracing")(request.args.at("enabled").get<bool>());
                    }
                    // Rebuilds the graph, with the accumulation buffer, when path tracing is on.
                    if (request.args.contains("accumulate")) {
                        br::extensions::MakeSettingSetter<bool>("pathTracingAccumulate")(request.args.at("accumulate").get<bool>());
                    }
                }
                response["accumulate"] = br::extensions::MakeSettingGetter<bool>("pathTracingAccumulate")();
                const auto accumulation = renderer.GetPathTracingAccumulation();
                response["accumulating"] = accumulation.buffer != nullptr;
                response["accumulated_frames"] = accumulation.framesSinceRestart;
                response["accumulation_restarts"] = accumulation.restarts;
                const auto& deviceManager = br::DeviceManager::GetInstance();
                response["enabled"] = br::extensions::MakeSettingGetter<bool>("enablePathTracing")();
                response["supported"] = deviceManager.GetPathTracingSupported();
                response["unsupported_reason"] = deviceManager.GetPathTracingUnsupportedReason();
                return response;
            };
            m_commands.Register("pathtracing.get", handler);
            m_commands.Register("pathtracing.set", handler);
        }
        {
            const br::diagnostics::ControlCommandRegistry::Handler handler = [this, &renderer, hwnd](const br::diagnostics::ControlRequest& request) {
                nlohmann::json response = nlohmann::json::object();
                if (request.command == "clod.vsm_perf.set" && !m_finished) {
                    throw std::runtime_error("cannot change VSM performance settings while profiling is active");
                }
                if (request.command == "clod.vsm_perf.set") {
							const float requestedWindInner = request.args.value(
								"dynamic_wind_inner_radius",
								br::extensions::MakeSettingGetter<float>(ProceduralWindInnerRadiusSettingName)());
							const float requestedWindOuter = request.args.value(
								"dynamic_wind_outer_radius",
								br::extensions::MakeSettingGetter<float>(ProceduralWindOuterRadiusSettingName)());
							if (requestedWindInner < 0.0f || requestedWindOuter < requestedWindInner) {
								throw std::runtime_error("DynamicWind radii require 0 <= inner <= outer");
							}
							br::extensions::MakeSettingSetter<float>(ProceduralWindInnerRadiusSettingName)(requestedWindInner);
							br::extensions::MakeSettingSetter<float>(ProceduralWindOuterRadiusSettingName)(requestedWindOuter);
							if (request.args.contains("skinned_shadow_radius")) {
								const float radius = request.args.at("skinned_shadow_radius").get<float>();
								if (radius < 0.0f) throw std::runtime_error("skinned_shadow_radius must be non-negative");
								const float innerRadius = br::extensions::MakeSettingGetter<float>(ProceduralWindInnerRadiusSettingName)();
								if (radius < innerRadius) {
									br::extensions::MakeSettingSetter<float>(ProceduralWindInnerRadiusSettingName)(radius);
								}
								br::extensions::MakeSettingSetter<float>(ProceduralWindOuterRadiusSettingName)(radius);
							}
							if (request.args.contains("skinned_shadow_dynamic_clipmap_count_override")) {
								int32_t requestedOverride = request.args.at(
									"skinned_shadow_dynamic_clipmap_count_override").get<int32_t>();
								if (requestedOverride < -1) {
									throw std::runtime_error("skinned shadow clipmap override must be -1 or non-negative");
								}
								const uint32_t activeClipmapCount =
									org::clod::g_clodSkinnedShadowActiveClipmapCount.load(std::memory_order_relaxed);
								if (requestedOverride >= 0 && activeClipmapCount != 0u) {
									requestedOverride = std::min(requestedOverride, static_cast<int32_t>(activeClipmapCount));
								}
								br::extensions::MakeSettingSetter<int32_t>(org::vsm::VsmSkinnedShadowDynamicClipmapCountOverrideSettingName)(
									requestedOverride);
							}
                    if (request.args.contains("page_budget")) {
                        br::extensions::MakeSettingSetter<uint32_t>(
                            org::vsm::VsmDirectionalPageRenderBudgetSettingName)(
                            request.args.at("page_budget").get<uint32_t>());
                    }
                    if (request.args.contains("upgrade_budget")) {
                        br::extensions::MakeSettingSetter<uint32_t>(
                            org::vsm::VsmDirectionalUpgradePageRenderBudgetSettingName)(
                            request.args.at("upgrade_budget").get<uint32_t>());
                    }
                    if (request.args.contains("cache_disabled")) {
                        br::extensions::MakeSettingSetter<bool>(
                            org::vsm::VsmDisableVirtualShadowPageCachingSettingName)(
                            request.args.at("cache_disabled").get<bool>());
                    }
                    if (request.args.contains("sw_raster_threshold")) {
                        br::extensions::MakeSettingSetter<uint32_t>(
                            org::clod::CLodVirtualShadowSoftwareRasterDiameterThresholdSettingName)(
                            std::min(
                                request.args.at("sw_raster_threshold").get<uint32_t>(),
                                0xFFFFu));
                    }
                    if (request.args.contains("dynamic_wind_bounds_cache_enabled")) {
                        br::extensions::MakeSettingSetter<bool>(org::clod::CLodDynamicWindBoundsCacheEnabledSettingName)(
                            request.args.at("dynamic_wind_bounds_cache_enabled").get<bool>());
                    }
                    if (request.args.contains("dynamic_wind_bounds_cache_mib")) {
                        br::extensions::MakeSettingSetter<uint32_t>(org::clod::CLodDynamicWindBoundsCacheMiBSettingName)(
                            std::min(request.args.at("dynamic_wind_bounds_cache_mib").get<uint32_t>(), 256u));
                    }
                    if (request.args.contains("dynamic_wind_vertex_cache_enabled")) {
                        br::extensions::MakeSettingSetter<bool>(org::clod::CLodDynamicWindVertexCacheEnabledSettingName)(
                            request.args.at("dynamic_wind_vertex_cache_enabled").get<bool>());
                    }
                    if (request.args.contains("dynamic_wind_vertex_cache_mib")) {
                        br::extensions::MakeSettingSetter<uint32_t>(org::clod::CLodDynamicWindVertexCacheMiBSettingName)(
                            std::min(request.args.at("dynamic_wind_vertex_cache_mib").get<uint32_t>(), 512u));
                    }
                    if (request.args.contains("directional_lod_bias")) {
                        br::extensions::MakeSettingSetter<float>(org::vsm::VsmDirectionalLodBiasSettingName)(
                            request.args.at("directional_lod_bias").get<float>());
                    }
                    if (request.args.contains("local_lod_bias")) {
                        br::extensions::MakeSettingSetter<float>(org::vsm::VsmLocalLodBiasSettingName)(
                            request.args.at("local_lod_bias").get<float>());
                    }
                    if (request.args.contains("local_moving_lod_bias")) {
                        br::extensions::MakeSettingSetter<float>(org::vsm::VsmLocalMovingLodBiasSettingName)(
                            request.args.at("local_moving_lod_bias").get<float>());
                    }
                    if (request.args.contains("local_force_invalidate")) {
                        br::extensions::MakeSettingSetter<bool>(org::vsm::VsmLocalForceInvalidateSettingName)(
                            request.args.at("local_force_invalidate").get<bool>());
                    }
                    if (request.args.contains("raster_mode")) {
                        const std::string mode = request.args.at("raster_mode").get<std::string>();
                        const org::clod::CLodVSMRasterMode rasterMode =
                            mode == "hardware" ? org::clod::CLodVSMRasterMode::HardwareOnly :
                            mode == "standard" ? org::clod::CLodVSMRasterMode::Standard :
                            mode == "reyes" ? org::clod::CLodVSMRasterMode::Reyes :
                            throw std::runtime_error(
                                "raster_mode must be 'hardware', 'standard', or 'reyes'");
                        br::extensions::MakeSettingSetter<org::clod::CLodVSMRasterMode>(
                            org::clod::CLodVSMRasterModeSettingName)(rasterMode);
                    }
                }
                response["page_budget"] = br::extensions::MakeSettingGetter<uint32_t>(
                    org::vsm::VsmDirectionalPageRenderBudgetSettingName)();
                response["upgrade_budget"] = br::extensions::MakeSettingGetter<uint32_t>(
                    org::vsm::VsmDirectionalUpgradePageRenderBudgetSettingName)();
                response["cache_disabled"] = br::extensions::MakeSettingGetter<bool>(
                    org::vsm::VsmDisableVirtualShadowPageCachingSettingName)();
                response["sw_raster_threshold"] = br::extensions::MakeSettingGetter<uint32_t>(
                    org::clod::CLodVirtualShadowSoftwareRasterDiameterThresholdSettingName)();
                response["directional_lod_bias"] = br::extensions::MakeSettingGetter<float>(
                    org::vsm::VsmDirectionalLodBiasSettingName)();
                response["local_lod_bias"] = br::extensions::MakeSettingGetter<float>(
                    org::vsm::VsmLocalLodBiasSettingName)();
                response["local_moving_lod_bias"] = br::extensions::MakeSettingGetter<float>(
                    org::vsm::VsmLocalMovingLodBiasSettingName)();
                response["local_force_invalidate"] = br::extensions::MakeSettingGetter<bool>(
                    org::vsm::VsmLocalForceInvalidateSettingName)();
						response["dynamic_wind_inner_radius"] = br::extensions::MakeSettingGetter<float>(ProceduralWindInnerRadiusSettingName)();
						response["dynamic_wind_outer_radius"] = br::extensions::MakeSettingGetter<float>(ProceduralWindOuterRadiusSettingName)();
						response["skinned_shadow_radius"] = br::extensions::MakeSettingGetter<float>(ProceduralWindOuterRadiusSettingName)();
						response["skinned_shadow_dynamic_clipmap_count_override"] =
							br::extensions::MakeSettingGetter<int32_t>(org::vsm::VsmSkinnedShadowDynamicClipmapCountOverrideSettingName)();
						response["skinned_shadow_effective_dynamic_clipmap_count"] =
							org::clod::g_clodSkinnedShadowEffectiveDynamicClipmapCount.load(std::memory_order_relaxed);
						response["skinned_shadow_clipmap_classification"] = nlohmann::json::array();
						const uint32_t activeShadowClipmapCount =
							org::clod::g_clodSkinnedShadowActiveClipmapCount.load(std::memory_order_relaxed);
						const uint32_t dynamicShadowClipmapMask =
							org::clod::g_clodSkinnedShadowDynamicClipmapMask.load(std::memory_order_relaxed);
						for (uint32_t clipmapIndex = 0u; clipmapIndex < activeShadowClipmapCount; ++clipmapIndex) {
							response["skinned_shadow_clipmap_classification"].push_back(
								(dynamicShadowClipmapMask & (1u << clipmapIndex)) != 0u ? "dynamic" : "static");
						}
						response["skinned_shadow_classification_generation"] =
							org::clod::g_clodSkinnedShadowClassificationGeneration.load(std::memory_order_relaxed);
						response["skinned_shadow_one_shot_invalidations"] =
							org::clod::g_clodSkinnedShadowOneShotInvalidationCount.load(std::memory_order_relaxed);
                response["dynamic_wind_bounds_cache_enabled"] = br::extensions::MakeSettingGetter<bool>(
                    org::clod::CLodDynamicWindBoundsCacheEnabledSettingName)();
                response["dynamic_wind_bounds_cache_mib"] = br::extensions::MakeSettingGetter<uint32_t>(
                    org::clod::CLodDynamicWindBoundsCacheMiBSettingName)();
                response["dynamic_wind_vertex_cache_enabled"] = br::extensions::MakeSettingGetter<bool>(
                    org::clod::CLodDynamicWindVertexCacheEnabledSettingName)();
                response["dynamic_wind_vertex_cache_mib"] = br::extensions::MakeSettingGetter<uint32_t>(
                    org::clod::CLodDynamicWindVertexCacheMiBSettingName)();
                const org::clod::CLodVSMRasterMode rasterMode = br::extensions::MakeSettingGetter<org::clod::CLodVSMRasterMode>(
                    org::clod::CLodVSMRasterModeSettingName)();
                response["raster_mode"] =
                    rasterMode == org::clod::CLodVSMRasterMode::HardwareOnly ? "hardware" :
                    rasterMode == org::clod::CLodVSMRasterMode::Reyes ? "reyes" : "standard";
                return response;
            };
            m_commands.Register("clod.vsm_perf.get", handler);
            m_commands.Register("clod.vsm_perf.set", handler);
        }
        // What the voxel raster's work was good for (docs/voxel-raster-metrics.md). Needs a process started with ORGCLOD_VOXEL_METRICS=1.
        m_commands.Register("clod.voxel_metrics.get", [](const br::diagnostics::ControlRequest&) {
            if (!org::clod::CLodVoxelRasterMetricsWanted()) throw std::runtime_error("start the process with ORGCLOD_VOXEL_METRICS=1");
            return nlohmann::json::parse(org::clod::CLodVoxelRasterMetricsJson());
        });
        m_commands.Register("clod.workgraph.reload", [this, &renderer, hwnd](const br::diagnostics::ControlRequest& request) {
            nlohmann::json response = nlohmann::json::object();
            if (!m_finished) throw std::runtime_error("cannot reload CLOD work graphs while profiling is active");
            response["reloaded_passes"] = br::diagnostics::ReloadCLodWorkGraphs();
            response["pipeline_epoch"] = br::diagnostics::GetPipelineEpoch();
            return response;
        });
        m_commands.Register("profile.run", [this, &renderer, hwnd](const br::diagnostics::ControlRequest& request) {
            nlohmann::json response = nlohmann::json::object();
            if (!m_configuration) throw std::runtime_error("profile.run needs --sampling-config");
            if (!m_finished) throw std::runtime_error("a profiling experiment is already active");
            StartExperiment(request.args.value("label", "experiment"), &renderer);
            response["experiment_id"] = m_experimentId;
            return response;
        });
        m_commands.Register("profile.status", [this, &renderer, hwnd](const br::diagnostics::ControlRequest& request) {
            nlohmann::json response = nlohmann::json::object();
            response["pid"] = GetCurrentProcessId();
            response["experiment_id"] = m_experimentId;
            response["active"] = !m_finished;
            response["finalized"] = m_finalized;
            response["phase"] = PhaseName();
            response["readiness_stable_frames"] = m_readyStableFrames;
            response["readiness_required_frames"] = m_configuration ? m_configuration->readyFrames : 0u;
            response["readiness_duration_ms"] = m_readinessDurationMs;
            response["attempted_samples"] = m_samples.size();
            response["accepted_samples"] = std::ranges::count_if(m_samples, [](const auto& sample) { return sample.accepted; });
            response["stopping_reason"] = m_stoppingReason;
            return response;
        });
        m_commands.Register("profile.cancel", [this, &renderer, hwnd](const br::diagnostics::ControlRequest& request) {
            nlohmann::json response = nlohmann::json::object();
            if (m_finished) throw std::runtime_error("no profiling experiment is active");
            Finish(renderer, "cancelled", "cancelled by control request", hwnd, 0);
            return response;
        });
        m_commands.Register("shutdown", [this, &renderer, hwnd](const br::diagnostics::ControlRequest& request) {
            nlohmann::json response = nlohmann::json::object();
            PostMessage(hwnd, WM_CLOSE, 0, 0);
            return response;
        });
    }

void DemoStatisticalSamplingRun::PumpControlRequests()
    {
        if (m_controlServer.Running()) m_commands.Serve(m_controlServer);
    }
