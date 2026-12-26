// Review 2026-12-26, area hair: what hair's passes leave out of their revisions (TypedRenderGraphPass::Revision). GPU test: it
// needs a D3D12 adapter, as samples/PlainOrgHost does, and skips (77) where the sample does.
//
//   hair_kept_recordings_test <hair-F1 | hair-F2>
//
// A graph that keeps recordings submits a pass's old command list again while its revision hash is unchanged, so the hash must
// change with every value Record bakes in ("a revision holds every value Record bakes into the list that can change without a
// rebuild", OpenRenderGraph's TypedRenderGraphPass.h). The test runs hair in the plain host, changes one setting, and compares
// the hashes of the running pass before and after it. It does not turn kept recordings on: it checks what they rely on.
//
// The host (targets, passes, scene, camera, groom) is the sample's, included as it is: its main is renamed.
//
// Exit codes: 0 the finding is fixed, 1 the bug is there, 2 the control or the setup is broken, 77 skipped.

#define main HairPlainOrgHostSampleMain
#include "../../../Plugins/Hair/samples/PlainOrgHost/main.cpp"
#undef main

namespace {

constexpr int kReviewBug = 1;
constexpr int kReviewBroken = 2;
constexpr std::uint32_t kPhaseFrames = 24u;

int ReviewBroken(const std::string& what)
{
    std::printf("CONTROL broken: %s\n", what.c_str());
    return kReviewBroken;
}

using PassMap = std::map<std::string, std::shared_ptr<org::RenderPass>>;

// Hair's extension, keeping the passes it gave the graph by name.
class CapturingHairExtension final : public HairExtension {
public:
    CapturingHairExtension(std::shared_ptr<HairRuntime> runtime, org::modules::IModuleHost* host, HairExtensionDesc desc, std::shared_ptr<PassMap> passes)
        : HairExtension(std::move(runtime), host, std::move(desc)), m_passes(std::move(passes)) {}

    void GatherStructuralPasses(org::RenderGraph& graph, std::vector<org::ExternalPassDesc>& out) override
    {
        const std::size_t first = out.size();
        HairExtension::GatherStructuralPasses(graph, out);
        for (std::size_t i = first; i < out.size(); ++i) (*m_passes)[out[i].name] = out[i].pass;
    }

private:
    std::shared_ptr<PassMap> m_passes;
};

// One frame as it ran: hair's plan, and the pass under test with its revision.
struct Sample {
    std::uint32_t phase = 0u;
    HairFramePlan plan;
    const org::RenderPass* pass = nullptr;
    std::uint64_t hash = 0u;
};

// For a broken control: the plan fields that differ between two frames. A difference outside the list is reported as such.
void PrintPlanDifferences(const Sample& a, const Sample& b)
{
    HairFramePlan before = a.plan;
    const HairFramePlan after = b.plan;
    std::printf("  phase %u -> phase %u (%s pass object, %s revision):", a.phase, b.phase, a.pass == b.pass ? "same" : "another", a.hash == b.hash ? "same" : "another");
    if (before == after) std::printf(" the plans are equal");
#define REGRESSION_NUMBER(field) \
    if (!(before.field == after.field)) std::printf(" %s %g->%g", #field, static_cast<double>(before.field), static_cast<double>(after.field)); \
    before.field = after.field;
#define REGRESSION_LIST(field) \
    if (!(before.field == after.field)) std::printf(" %s", #field); \
    before.field = after.field;
    REGRESSION_LIST(instances) REGRESSION_LIST(levelGroupFirst) REGRESSION_LIST(meshFields)
    REGRESSION_NUMBER(select) REGRESSION_NUMBER(simulate) REGRESSION_NUMBER(rod) REGRESSION_NUMBER(cosserat) REGRESSION_NUMBER(simulateGroups) REGRESSION_NUMBER(fastGroups)
    REGRESSION_NUMBER(fastLanesLog2) REGRESSION_NUMBER(mainLanesLog2) REGRESSION_NUMBER(gatherPoints) REGRESSION_NUMBER(restInline) REGRESSION_NUMBER(team)
    REGRESSION_NUMBER(rodTheta) REGRESSION_NUMBER(teamCooperative) REGRESSION_NUMBER(teamOrder) REGRESSION_NUMBER(split) REGRESSION_NUMBER(splitRounds)
    REGRESSION_NUMBER(splitRows) REGRESSION_NUMBER(grid) REGRESSION_NUMBER(gridAir) REGRESSION_NUMBER(gridGroupFirst) REGRESSION_NUMBER(gridGroups)
    REGRESSION_NUMBER(airField) REGRESSION_NUMBER(contacts) REGRESSION_NUMBER(contactBuckets) REGRESSION_NUMBER(contactNodes) REGRESSION_NUMBER(contactCell)
    REGRESSION_NUMBER(airGroupFirst) REGRESSION_NUMBER(airGroups) REGRESSION_NUMBER(airPressureIterations) REGRESSION_NUMBER(evaluateGroups)
    REGRESSION_NUMBER(evaluatePgi) REGRESSION_NUMBER(rasterRows) REGRESSION_NUMBER(rasterCulled) REGRESSION_NUMBER(reactiveMask) REGRESSION_NUMBER(volumeVoxels)
    REGRESSION_NUMBER(volumeRows) REGRESSION_NUMBER(shadows) REGRESSION_NUMBER(shadowEvaluateGroups) REGRESSION_NUMBER(shadowRasterRows) REGRESSION_NUMBER(probe)
    REGRESSION_NUMBER(rootCheckCount) REGRESSION_NUMBER(colliderRows)
#undef REGRESSION_LIST
#undef REGRESSION_NUMBER
    if (!(before == after)) std::printf(" (and a field this list does not name)");
    std::printf("; grid %d, gridAir %d, team %d after\n", after.grid ? 1 : 0, after.gridAir ? 1 : 0, after.team ? 1 : 0);
}

int Evaluate(std::string_view finding, const std::vector<Sample>& samples)
{
    // Phases: 0 as it starts, 1 the same again (steady), 2 the setting under test changed, 3 a field the revision does hold
    // changed. Control one: equal plans of the running pass give equal hashes. Control two: phase 3's plan gives another hash.
    bool steady = false;
    for (const Sample& a : samples) {
        if (a.phase != 1u) continue;
        for (const Sample& b : samples) {
            if (b.phase != 1u || &a == &b || a.pass != b.pass || !(a.plan == b.plan)) continue;
            if (a.hash != b.hash) continue; // a pipeline may still land
            steady = true;
        }
    }
    if (!steady) return ReviewBroken("no two steady frames have the same plan and the same revision");
    bool sensitive = false;
    for (const Sample& a : samples) {
        for (const Sample& b : samples) {
            if (a.phase == 1u && b.phase == 3u && a.pass == b.pass && a.plan.select != b.plan.select && a.hash != b.hash) sensitive = true;
        }
    }
    if (!sensitive) return ReviewBroken("a changed plan field the revision holds (select) did not change it");
    std::puts("CONTROL ok");

    std::uint32_t pairs = 0u;
    std::uint32_t equal = 0u;
    for (const Sample& a : samples) {
        if (a.phase != 1u) continue;
        for (const Sample& b : samples) {
            if (b.phase != 2u || a.pass != b.pass) continue;
            HairFramePlan before = a.plan;
            const HairFramePlan after = b.plan;
            if (finding == "hair-F1") {
                if (before.gridAir || !after.gridAir) continue;
                before.gridAir = true;
            }
            if (!(before == after)) continue;
            ++pairs;
            if (a.hash == b.hash) ++equal;
        }
    }
    if (pairs == 0u) {
        // The last frame of phase 1 against the first and the last of phase 2.
        const Sample* last = nullptr;
        const Sample* firstChanged = nullptr;
        const Sample* lastChanged = nullptr;
        for (const Sample& sample : samples) {
            if (sample.phase == 1u) last = &sample;
            if (sample.phase == 2u && !firstChanged) firstChanged = &sample;
            if (sample.phase == 2u) lastChanged = &sample;
        }
        if (last && firstChanged) PrintPlanDifferences(*last, *firstChanged);
        if (last && lastChanged) PrintPlanDifferences(*last, *lastChanged);
        return ReviewBroken("no two frames differ in the setting under test alone");
    }
    if (equal != 0u) {
        std::printf("BUG %s: expected another revision of %s after %s, got the same in %u of %u pairs of frames\n", std::string(finding).c_str(),
            finding == "hair-F1" ? "Hair::Grid" : "Hair::Shade", finding == "hair-F1" ? "shielding turned on with the physical drag (plan.gridAir)" : "punctual lights turned off",
            equal, pairs);
        return kReviewBug;
    }
    return kPass;
}

int RunReview(std::string_view finding)
{
    const char* const passName = finding == "hair-F1" ? "Hair::Grid" : "Hair::Shade";

    // The device, as the sample picks it.
    Microsoft::WRL::ComPtr<IDXGIFactory6> factory;
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)))) return ReviewBroken("no DXGI factory");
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
    if (rhi::Failed(rhi::CreateD3D12Device(create, device)) || !device) return ReviewBroken("the D3D12 device could not be created");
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

    std::vector<Sample> samples;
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
        HairSimSettings sim = hairRuntime->SimSettings();
        sim.enabled = true;
        sim.grid = true;
        if (finding == "hair-F1") {
            // The physical drag from the start, without shielding: no air pass. Switching the drag model itself would not isolate the air
            // pass: the team kernel takes only the rate, so plan.team, which the revision holds, changes with it.
            sim.dragModel = HairDragModel::Physical;
            sim.shielding = false;
            sim.airflow = false;
            sim.tiers = false; // the instance keeps its grid at any distance
        }
        hairRuntime->SetSimSettings(sim);
        std::string error;
        const auto asset = hairRuntime->LoadGroom(GroomRequest(), error);
        if (!asset || !hairRuntime->AttachGroom(*asset, kRigidEntity, "", HairMaterial{}, error)) {
            hairRuntime->Shutdown();
            return ReviewBroken("the groom did not load or attach: " + error);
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

        auto passes = std::make_shared<PassMap>();
        {
            org::GraphHost graphHost({ .runtime = runtime });
            graphHost.AddExtension("sample.host", [resources] { return std::make_unique<HostExtension>(resources); });
            graphHost.AddExtension("sample.hair", [hairRuntime, &moduleHost, shaderDirectory, passes] {
                return std::make_unique<CapturingHairExtension>(hairRuntime, &moduleHost, HairExtensionDesc{ shaderDirectory }, passes);
            }, {}, HairBindings());
            try {
                for (std::uint32_t frame = 0; frame < 4u * kPhaseFrames && failure.empty(); ++frame) {
                    const std::uint32_t phase = frame / kPhaseFrames;
                    if (frame == 2u * kPhaseFrames && finding == "hair-F1") {
                        sim = hairRuntime->SimSettings();
                        sim.shielding = true;
                        hairRuntime->SetSimSettings(sim);
                    }
                    if (frame == 3u * kPhaseFrames) {
                        // A field the revision holds, with everything else as in phase 1: frozen, the select pass does not run.
                        if (finding == "hair-F1") {
                            sim = hairRuntime->SimSettings();
                            sim.shielding = false;
                            hairRuntime->SetSimSettings(sim);
                        }
                        HairLodSettings lod = hairRuntime->LodSettings();
                        lod.freeze = true;
                        hairRuntime->SetLodSettings(lod);
                    }
                    sampleScene->RunSceneUpdate();

                    auto hairFrame = std::make_shared<HairFrame>();
                    hairFrame->host.frameNumber = frame + 1u;
                    hairFrame->host.outputWidth = kWidth;
                    hairFrame->host.outputHeight = kHeight;
                    hairFrame->host.imageBasedLighting = true;
                    hairFrame->host.punctualLights = !(finding == "hair-F2" && phase == 2u);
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
                    graphHost.ExecuteFrame(&data, [&](org::RenderGraph&) {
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

                    const auto found = passes->find(passName);
                    if (found == passes->end() || !found->second) {
                        failure = std::string("hair gave the graph no ") + passName;
                        break;
                    }
                    Sample sample;
                    sample.phase = phase;
                    sample.plan = hairRuntime->FramePlan();
                    sample.pass = found->second.get();
                    if (!found->second->RevisionHash(sample.hash)) {
                        // A pass without a revision is never kept: that would be a (slow) fix.
                        sample.hash = frame + 1u;
                    }
                    samples.push_back(std::move(sample));
                }
            } catch (const std::exception& e) {
                failure = e.what();
            }
            (void)device.Get().WaitIdle();
        }
        passes->clear();
        if (failure.empty() && pipelines.FailedPipelineCount() != 0u) failure = "a pipeline failed to build";
        hairRuntime->Shutdown();
        hairRuntime.reset();
        resources.reset();
        (void)device.Get().WaitIdle();
        runtime.reset();
        scheduler.Shutdown();
    }
    if (!failure.empty()) return ReviewBroken(failure);
    return Evaluate(finding, samples);
}

} // namespace

int main(int argc, char** argv)
{
    const std::string_view finding = argc > 1 ? argv[1] : "";
    if (finding != "hair-F1" && finding != "hair-F2") {
        std::puts("usage: hair_kept_recordings_test <hair-F1 | hair-F2>");
        return kReviewBroken;
    }
    try {
        return RunReview(finding);
    } catch (const std::exception& e) {
        return ReviewBroken(e.what());
    }
}
