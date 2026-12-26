// What a graph waits for after hair's rasterization. Hair's raster pass clears its targets and then writes them from compute
// kernels, so the barrier between that pass and the next one that uses a target must wait for compute shading. A barrier that
// waits only for the clear lets the next pass read the target while the kernels still write it. GPU test: it needs a D3D12
// adapter, as samples/PlainOrgHost does, and skips (77) where the sample does.
//
// The expected value: D3D12's enhanced barriers and Vulkan's synchronization both make a barrier wait for the stages in its
// "before" scope and no others. The kernels run in the compute stage, so that scope must hold it (ComputeShading, AllShading,
// NonPixelShading or All). The test runs layered hair in the plain host and reads the schedule its graph executes
// (RenderGraph::TraceSelectedSchedule), and the commands the raster pass records (org::PassNotes): a barrier from the clear stage
// to the compute stage must stand between its clears and the next kernel. Nothing here depends on whether a frame came out wrong.
//
// The host (targets, passes, scene, camera, groom) is the sample's, included as it is: its main is renamed.
//
// Exit codes: 0 the barriers wait for the kernels and the kernels for the clears, 1 they do not, 2 the control or the setup is broken, 77 skipped.

#define main HairPlainOrgHostSampleMain
#include "../../../Plugins/Hair/samples/PlainOrgHost/main.cpp"
#undef main

#include "Render/PassNotes.h"
#include "Render/RenderGraph/ScheduleTrace.h"

#include <atomic>

namespace {

constexpr int kSyncBug = 1;
constexpr int kSyncBroken = 2;
constexpr std::uint32_t kSyncFrames = 40u; // the targets of the layers are declared a few frames in

int SyncBroken(const std::string& what)
{
    std::printf("CONTROL broken: %s\n", what.c_str());
    return kSyncBroken;
}

bool WaitsForCompute(std::uint64_t sync)
{
    constexpr auto shading = static_cast<std::uint64_t>(rhi::ResourceSyncState::All) | static_cast<std::uint64_t>(rhi::ResourceSyncState::ComputeShading) |
        static_cast<std::uint64_t>(rhi::ResourceSyncState::AllShading) | static_cast<std::uint64_t>(rhi::ResourceSyncState::NonPixelShading);
    return (sync & shading) != 0u;
}

// What Hair::Raster records: the kernels that run after a clear with no barrier between the clear and them.
struct RasterCommands final : rhi::notes::Sink {
    static inline std::atomic<std::uint32_t> clears{ 0u }, kernels{ 0u }, unsynchronized{ 0u };
    bool pending = false; // a clear nothing has waited for yet

    void Kernel() noexcept
    {
        ++kernels;
        if (pending) ++unsynchronized;
    }
    void Pass(const rhi::PassBeginInfo&) noexcept override {}
    void Area(const rhi::Viewport&) noexcept override {}
    void Scissor(const rhi::ScissorRect&) noexcept override {}
    void Push(const uint32_t*, uint32_t) noexcept override {}
    void Dispatch(uint32_t, uint32_t, uint32_t) noexcept override { Kernel(); }
    void Indirect() noexcept override { Kernel(); }
    void Source(std::string_view, uint32_t, bool) noexcept override {}
    void Copy(uint32_t, uint32_t) noexcept override {}
    void ClearUav(const rhi::UavClearInfo&, const uint32_t*, bool) noexcept override
    {
        ++clears;
        pending = true;
    }
    void Barriers(const rhi::BarrierBatch& batch) noexcept override
    {
        const auto has = [](auto value, auto bit) { return (static_cast<std::uint64_t>(value) & static_cast<std::uint64_t>(bit)) != 0u; };
        for (const auto& barrier : batch.globals) {
            // The access matters on Vulkan, where a clear is a transfer write.
            const bool fromClear = has(barrier.beforeSync, rhi::ResourceSyncState::ClearUnorderedAccessView) &&
                has(barrier.beforeAccess, rhi::ResourceAccessType::UnorderedAccessClear);
            if (fromClear && WaitsForCompute(static_cast<std::uint64_t>(barrier.afterSync))) pending = false;
        }
    }
};

// Passes are recorded on any thread, each on one.
struct RasterObserver final : org::PassNotes {
    rhi::notes::Sink* Begin(std::string_view pass, bool, bool) noexcept override
    {
        if (pass.find("Hair::Raster") == std::string_view::npos) return nullptr;
        thread_local RasterCommands sink;
        sink.pending = false;
        return &sink;
    }
    void End(rhi::notes::Sink*) noexcept override {}
    bool WantsRuns() noexcept override { return false; }
    void Ran(std::string_view) noexcept override {}
};

int EvaluateSchedule(const org::ScheduleTrace& trace, const HairFramePlan& plan)
{
    if (plan.renderPath != HairRenderPath::Layered || plan.instances.empty() || plan.rasterRows == 0u)
        return SyncBroken("the last frame rasterized no layered hair");
    const std::array<std::string_view, 4> targets{ "Hair.Visibility", "Hair.Coverage", "Hair.Layer1", "Hair.Layer2" };
    std::uint32_t changes = 0u;
    std::uint32_t wrong = 0u;
    std::uint32_t others = 0u;
    std::string first;
    for (const auto& pass : trace.passes) {
        for (const auto& change : pass.stateChanges) {
            // The composite's mask, which it clears in a frame without hair and writes in the others.
            if (change.previousPass < trace.passes.size() && trace.passes[change.previousPass].name.find("Hair::Composite") != std::string::npos &&
                trace.resources.at(change.resource).name.find("Hair.ReactiveMask") != std::string::npos) {
                ++changes;
                if (!WaitsForCompute(change.beforeSync)) {
                    ++wrong;
                    if (first.empty()) first = "Hair.ReactiveMask before " + pass.name;
                }
                continue;
            }
            if (change.previousPass >= trace.passes.size() || trace.passes[change.previousPass].name.find("Hair::Raster") == std::string::npos) continue;
            const std::string& resource = trace.resources.at(change.resource).name;
            if (std::ranges::none_of(targets, [&](std::string_view target) { return resource.find(target) != std::string::npos; })) {
                // What the pass declares as plain unordered access.
                if (change.beforeWrite && WaitsForCompute(change.beforeSync)) ++others;
                continue;
            }
            ++changes;
            if (WaitsForCompute(change.beforeSync)) continue;
            ++wrong;
            if (first.empty()) first = resource + " before " + pass.name;
        }
    }
    if (others == 0u) return SyncBroken("no barrier after Hair::Raster waits for compute, not even for its plain unordered access buffers");
    if (changes == 0u) return SyncBroken("no pass uses hair's targets after Hair::Raster");
    if (RasterCommands::clears == 0u || RasterCommands::kernels == 0u) return SyncBroken("Hair::Raster's clears or kernels were not seen");
    std::puts("CONTROL ok");
    if (wrong != 0u) {
        std::printf("BUG access-1: expected every barrier on a target of Hair::Raster or Hair::Composite to wait for compute shading, got %u of %u that do not (first: %s)\n",
            wrong, changes, first.c_str());
        return kSyncBug;
    }
    if (const std::uint32_t kernels = RasterCommands::unsynchronized; kernels != 0u) {
        std::printf("BUG access-1: expected a barrier between the clears of Hair::Raster and its kernels, got %u of %u kernels without one\n",
            kernels, RasterCommands::kernels.load());
        return kSyncBug;
    }
    return kPass;
}

int RunSync()
{
    // Before the graphs run, and it outlives their threads.
    static RasterObserver observer;
    if (!org::PassNotes::Add(&observer)) return SyncBroken("the pass observer was refused");

    // The device, as the sample picks it.
    Microsoft::WRL::ComPtr<IDXGIFactory6> factory;
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)))) return SyncBroken("no DXGI factory");
    Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
    for (UINT index = 0;; ++index) {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> candidate;
        if (FAILED(factory->EnumAdapterByGpuPreference(index, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&candidate)))) break;
        DXGI_ADAPTER_DESC1 description{};
        if (SUCCEEDED(candidate->GetDesc1(&description)) && !(description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
            adapter = candidate;
            break;
        }
    }
    if (!adapter) {
        std::puts("SKIP: no hardware adapter");
        return kSkip;
    }
    rhi::DeviceCreateInfo create{};
    create.backend = rhi::Backend::D3D12;
    create.nativeAdapter = adapter.Get();
    create.framesInFlight = 2;
    create.enableDebug = false;
    rhi::DevicePtr device;
    if (rhi::Failed(rhi::CreateD3D12Device(create, device)) || !device) return SyncBroken("the D3D12 device could not be created");
    const org::modules::DeviceInfo deviceInfo = org::modules::QueryDeviceInfo(device.Get());
    if (!deviceInfo.meshShaders || !deviceInfo.waveOps) {
        std::puts("SKIP: no mesh shaders or wave operations");
        return kSkip;
    }
    const auto exeDir = ExecutableDirectory();
    org::services::ShaderCompiler compiler(exeDir / "PlainOrgHostShaderCache", exeDir);
    if (!compiler.Available()) {
        std::puts("SKIP: dxcompiler.dll is not available beside the executable");
        return kSkip;
    }

    std::shared_ptr<const org::ScheduleTrace> trace;
    HairFramePlan plan;
    std::string failure;
    {
        org::async::TbbScheduler scheduler({ .workers = 2 });
        auto runtime = org::Runtime::Create({ .device = device.Get(), .backend = rhi::Backend::D3D12,
            .tasks = org::async::CreateSchedulerTaskService(scheduler) });
        org::modules::DefaultModulePipelineServiceDesc pipelineDesc;
        pipelineDesc.device = device.Get();
        pipelineDesc.compiler = &compiler;
        pipelineDesc.shaderRoot = exeDir;
        pipelineDesc.warningsAsErrors = false;
        pipelineDesc.log = [](std::string_view message) { std::fprintf(stderr, "%.*s\n", static_cast<int>(message.size()), message.data()); };
        org::modules::DefaultModulePipelineService pipelines(std::move(pipelineDesc));
        pipelines.RegisterShaderRoot({ "PlainOrgHost/", exeDir / "PlainOrgHostShaders", { "Host::" } });
        org::modules::DefaultModuleHost moduleHost(device.Get());
        moduleHost.Provide<org::modules::IModulePipelineService>(&pipelines);
        const auto shaderDirectory = exeDir / "HairShaders";
        RegisterFallbackHairShaderInterfaces(moduleHost.ShaderInterfaces(), shaderDirectory);

        auto resources = std::make_shared<HostResources>();
        resources->pipelines = &pipelines;
        resources->sceneColor = MakeTarget("Host.SceneColor", rhi::Format::R16G16B16A16_Float, 4, false);
        resources->motion = MakeTarget("Host.Motion", rhi::Format::R16G16_Float, 2, false);
        resources->projectedDepth = MakeTarget("Host.ProjectedDepth", rhi::Format::R32_Float, 1, false);
        resources->presentation = MakeTarget("Host.Presentation", rhi::Format::R8G8B8A8_UNorm, 4, true);
        resources->camera = MakeStructured("HairHost.Camera", 1u, sizeof(scene::Camera));
        resources->instanceTransforms = MakeStructured("HairHost.InstanceTransforms", kTransformRows, sizeof(scene::InstanceTransformPrefix));
        resources->skinningInstances = MakeStructured("HairHost.SkinningInstances", 1u, sizeof(scene::SkinningInstanceInfo));
        resources->boneMatrices = MakeStructured("HairHost.BoneMatrices", 2u, sizeof(scene::BoneMatrix));
        resources->lighting = MakeStructured("HairHost.Lighting", 1u, sizeof(HairFallbackLightingGPU));
        resources->colorPitch = AlignedPitch(kWidth * 8u);
        resources->depthPitch = AlignedPitch(kWidth * 4u);
        resources->colorReadback = org::Buffer::CreateShared(rhi::ContentLifetime::Transient, rhi::HeapType::Readback, std::uint64_t(resources->colorPitch) * kHeight);
        resources->depthReadback = org::Buffer::CreateShared(rhi::ContentLifetime::Transient, rhi::HeapType::Readback, std::uint64_t(resources->depthPitch) * kHeight);

        // Hair, one instance on the rigid entity: nothing moves, so the plans of steady frames are equal.
        auto sampleScene = std::make_shared<SampleScene>();
        auto hairRuntime = std::make_shared<HairRuntime>(SampleCapacities());
        hairRuntime->Initialize(sampleScene, &moduleHost);
        HairRenderSettings render = hairRuntime->RenderSettings();
        render.path = HairRenderPath::Layered;
        render.reactiveMask = false;
        render.lights = HairLightLookup::List;
        hairRuntime->SetRenderSettings(render);
        std::string error;
        const auto asset = hairRuntime->LoadGroom(GroomRequest(), error);
        if (!asset || !hairRuntime->AttachGroom(*asset, kRigidEntity, "", HairMaterial{}, error)) {
            hairRuntime->Shutdown();
            return SyncBroken("the groom did not load or attach: " + error);
        }

        const SampleCamera camera;
        const scene::Camera cameraContract = camera.Contract();
        const XMMATRIX model = DirectX::XMMatrixIdentity();
        std::array<scene::InstanceTransformPrefix, kTransformRows> transformRows{};
        std::array<HairObjectMatrices, kTransformRows> cpuRows{};
        for (std::uint32_t row = 0; row < kTransformRows; ++row) {
            transformRows[row] = { ToScene(model), ToScene(model) };
            cpuRows[row] = { ToHair(model), ToHair(model) };
        }
        scene::SkinningInstanceInfo skinning{};
        skinning.previousTransformOffsetMatrices = 1u;
        skinning.boneCount = 1u;
        skinning.stableSceneId = 1u;
        HairFallbackLightingGPU lighting{};
        lighting.sunDirection[1] = 1.0f;
        lighting.sunRadiance[0] = lighting.sunRadiance[1] = lighting.sunRadiance[2] = 3.0f;
        const std::array<scene::BoneMatrix, 2> bones{ ToScene(DirectX::XMMatrixIdentity()), ToScene(DirectX::XMMatrixIdentity()) };

        {
            org::GraphHost graphHost({ .runtime = runtime });
            graphHost.AddExtension("sample.host", [resources] { return std::make_unique<HostExtension>(resources); });
            graphHost.AddExtension("sample.hair", [hairRuntime, &moduleHost, shaderDirectory] {
                return std::make_unique<HairExtension>(hairRuntime, &moduleHost, HairExtensionDesc{ shaderDirectory });
            }, {}, HairBindings());
            try {
                for (std::uint32_t frame = 0; frame < kSyncFrames && failure.empty(); ++frame) {
                    sampleScene->RunSceneUpdate();

                    auto hairFrame = std::make_shared<HairFrame>();
                    hairFrame->host.frameNumber = frame + 1u;
                    hairFrame->host.outputWidth = kWidth;
                    hairFrame->host.outputHeight = kHeight;
                    hairFrame->host.imageBasedLighting = true;
                    hairFrame->host.punctualLights = true;
                    hairFrame->inputs.frameNumber = frame + 1u;
                    hairFrame->inputs.objects = { kTransformRows, std::make_shared<SampleFrameTransforms>(cpuRows) };
                    hairFrame->inputs.renderWidth = kWidth;
                    hairFrame->inputs.renderHeight = kHeight;
                    hairFrame->inputs.cameraPosition = { camera.position.x, camera.position.y, camera.position.z };
                    hairFrame->inputs.deltaSeconds = kDeltaSeconds;
                    hairFrame->inputs.mainView = camera.HairMainView();
                    SampleFrameData data;
                    data.frames.Put<HairFrame>(std::move(hairFrame));

                    runtime->WakeDeleter();
                    graphHost.ExecuteFrame(&data, [&](org::RenderGraph& graph) {
                        // The schedule selected so far: the previous frame's, whose plan was kept below.
                        if (frame + 1u == kSyncFrames) trace = graph.TraceSelectedSchedule(UINT32_MAX);
                        BUFFER_UPLOAD(&cameraContract, sizeof(cameraContract), org::runtime::UploadTarget::FromShared(resources->camera), 0);
                        BUFFER_UPLOAD(transformRows.data(), sizeof(transformRows), org::runtime::UploadTarget::FromShared(resources->instanceTransforms), 0);
                        BUFFER_UPLOAD(&skinning, sizeof(skinning), org::runtime::UploadTarget::FromShared(resources->skinningInstances), 0);
                        BUFFER_UPLOAD(bones.data(), sizeof(bones), org::runtime::UploadTarget::FromShared(resources->boneMatrices), 0);
                        BUFFER_UPLOAD(&lighting, sizeof(lighting), org::runtime::UploadTarget::FromShared(resources->lighting), 0);
                    });
                    if (rhi::Failed(device.Get().WaitIdle())) {
                        failure = "the device was lost";
                        break;
                    }

                    if (frame + 2u == kSyncFrames) plan = hairRuntime->FramePlan();
                }
            } catch (const std::exception& e) {
                failure = e.what();
            }
            (void)device.Get().WaitIdle();
        }
        if (failure.empty() && pipelines.FailedPipelineCount() != 0u) failure = "a pipeline failed to build";
        hairRuntime->Shutdown();
        hairRuntime.reset();
        resources.reset();
        (void)device.Get().WaitIdle();
        runtime.reset();
        scheduler.Shutdown();
    }
    if (!failure.empty()) return SyncBroken(failure);
    if (!trace) return SyncBroken("the graph has no selected schedule");
    return EvaluateSchedule(*trace, plan);
}

} // namespace

int main()
{
    try {
        return RunSync();
    } catch (const std::exception& e) {
        return SyncBroken(e.what());
    }
}
