// Review 2026-12-26, round 6, area screen: the wind frame state (Wind::FrameState) the grass, hair and tree shaders read, as the module's
// own per-graph resources publish it. A WARP device, a few small buffers and no GPU work. The argument names the finding; ctest runs each
// in a process of its own.
//   screen-3  A world whose wind cache cannot be loaded keeps the previous world's wind field.
//   screen-4  A new graph's wind clock starts at zero again.
//   reach     Instances are culled with bounds grown by WindPoseReach, which must hold every pose the simulation can make.
// Returns 0: passed, 1: the bug, 2: a control or the setup failed, 77: no WARP adapter.

// WindSharedResources is in the module's translation unit, in an anonymous namespace.
#include "../../src/ProceduralWindExtension.cpp"

#include <Render/Runtime/IUploadPolicyService.h>
#include <Render/Runtime/RuntimeDevice.h>
#include <Render/Runtime/UploadPolicyServiceAccess.h>
#include <rhi.h>

#include <dxgi1_6.h>
#include <wrl/client.h>

#include <cstdio>
#include <exception>
#include <random>

namespace {

using namespace br::wind;

#define SETUP(condition) do { if (!(condition)) { std::printf("SETUP FAILED line %d: %s\n", __LINE__, #condition); return 2; } } while (false)

// The scene and the services are read by UpdateTypes and the passes only, which this test does not run.
std::shared_ptr<WindSharedResources> MakeGraphResources(const std::shared_ptr<ProceduralWindRuntime>& runtime,
    const std::shared_ptr<WindTypeBlockCache>& shared)
{
    return std::make_shared<WindSharedResources>(runtime, std::make_shared<const ProceduralWindExtension::PassHost>(), shared);
}

// One frame, in the order the passes run it: WindResidencyPass's field update, then the frame state.
DynamicWindFrameGPU Frame(WindSharedResources& resources, float deltaTime)
{
    resources.UpdateFieldPair();
    resources.AdvanceAndPublishFrame(deltaTime, WindFrameSettings{});
    DynamicWindFrameGPU frame{};
    const auto bytes = resources.frameState->CaptureCpuShadowBytes();
    if (bytes.size() == sizeof(frame)) std::memcpy(&frame, bytes.data(), sizeof(frame));
    return frame;
}

// Expected value: ProceduralWindRuntime::SetWorldCache, "A failed world transition must never leave the previous world's field active".
int StaleField()
{
    const std::array<Float3, 4> positions{ Float3{ 0, 0, 0 }, Float3{ 8192, 0, 0 }, Float3{ 8192, 8192, 0 }, Float3{ 0, 8192, 0 } };
    const std::array<std::uint32_t, 6> indices{ 0, 1, 2, 0, 2, 3 };
    WindBakeSettings settings;
    settings.cellSize = 2048.0f;
    const auto bake = BakeLevel0WindField({ positions, indices }, 42u, settings);
    SETUP(bake.error.empty());
    const auto directory = std::filesystem::temp_directory_path();
    const auto path = directory / "review6_screen_wind.sarpwind";
    std::string error;
    SETUP(SaveWindCache(path, bake, &error));

    auto runtime = std::make_shared<ProceduralWindRuntime>();
    const bool loaded = runtime->SetWorldCache(1u, path, &error);
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    SETUP(loaded);
    const auto resources = MakeGraphResources(runtime, std::make_shared<WindTypeBlockCache>());
    const auto first = Frame(*resources, 0.016f);

    // The control: the first world's field is published, and a graph made after the failed change publishes none.
    const bool refused = !runtime->SetWorldCache(2u, directory / "review6_screen_no_such_world.sarpwind", &error);
    const auto fresh = Frame(*MakeGraphResources(runtime, std::make_shared<WindTypeBlockCache>()), 0.016f);
    if (first.fieldValid != 1u || !refused || fresh.fieldValid != 0u) {
        std::printf("CONTROL FAILED: fieldValid %u in world 1, change refused %d, fieldValid %u in a new graph\n", first.fieldValid,
            refused ? 1 : 0, fresh.fieldValid);
        return 2;
    }
    std::puts("CONTROL ok");

    const auto second = Frame(*resources, 0.016f);
    if (second.fieldValid != 0u) {
        std::printf("BUG screen-3: expected fieldValid 0 in a world without a wind cache, got %u with the previous world's cell size %g\n",
            second.fieldValid, second.fieldCellSize);
        return 1;
    }
    std::puts("PASS screen-3");
    return 0;
}

// Expected value: the elapsed time of the frames so far. The shaders take every phase of the wind from it, so it has to go on when the
// graph is built again, as the type blocks and capacities do (WindTypeBlockCache, shared by an extension's graphs).
int RestartedClock()
{
    auto runtime = std::make_shared<ProceduralWindRuntime>();
    const auto shared = std::make_shared<WindTypeBlockCache>();
    const auto running = MakeGraphResources(runtime, shared);
    for (int i = 0; i < 40; ++i) (void)Frame(*running, 0.25f);
    const auto last = Frame(*running, 0.25f);
    if (last.currentTime != 10.25f || last.previousTime != 10.0f) {
        std::printf("CONTROL FAILED: expected times 10.25 and 10 after 41 frames of 0.25 s, got %g and %g\n", last.currentTime, last.previousTime);
        return 2;
    }
    std::puts("CONTROL ok");

    const auto next = Frame(*MakeGraphResources(runtime, shared), 0.25f);
    if (next.currentTime != 10.5f || next.previousTime != 10.25f) {
        std::printf("BUG screen-4: expected times 10.5 and 10.25 in the next graph's first frame, got %g and %g\n", next.currentTime,
            next.previousTime);
        return 1;
    }
    std::puts("PASS screen-4");
    return 0;
}

// A trunk of eight joints with a branch of four on every other one. Points anywhere in the bind sphere, moved as SimulateWindInstancesCS moves
// them (three turns about each joint on the way to the root) with axes at random and angles as large as the wind allows.
int Reach()
{
    using namespace DirectX;
    std::mt19937 random(7);
    std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
    const auto direction = [&] {
        for (;;) {
            const XMVECTOR v = XMVectorSet(unit(random), unit(random), unit(random), 0.0f);
            if (const float l = XMVectorGetX(XMVector3Length(v)); l > 0.1f && l < 1.0f) return XMVectorScale(v, 1.0f / l);
        }
    };
    WindTypeGPU type;
    type.firstBone = 3u; // rows of another type come first
    std::vector<WindBoneGPU> bones(type.firstBone);
    std::vector<XMVECTOR> pivots(type.firstBone);
    const auto add = [&](std::uint32_t parent, XMVECTOR pivot, bool trunk) {
        WindBoneGPU bone;
        bone.parentEntry = parent;
        bone.simulationGroup = trunk ? 0u : 1u;
        bone.influence = trunk ? 1.0f : 0.8f;
        bone.meanBend = trunk ? 0.035f : 0.020f;
        bone.parallelAmplitude = trunk ? 0.018f : 0.025f;
        bone.perpendicularRatio = trunk ? 0.20f : 0.35f;
        bone.torsionRatio = trunk ? 0.05f : 0.08f;
        bone.maximumAngle = trunk ? 0.12f : 0.16f;
        bone.weights = { 1.0f, 0.45f, 0.20f };
        XMStoreFloat4x4(&bone.bindGlobal, XMMatrixTranslationFromVector(pivot));
        bones.push_back(bone);
        pivots.push_back(pivot);
        return static_cast<std::uint32_t>(bones.size() - 1u);
    };
    std::uint32_t trunk = kInvalidSimulationGroup;
    for (int i = 0; i < 8; ++i) {
        trunk = add(trunk, XMVectorSet(0.0f, static_cast<float>(i), 0.0f, 1.0f), true);
        if (i % 2 == 0) continue;
        auto branch = trunk;
        for (int k = 1; k <= 4; ++k) branch = add(branch, XMVectorSet(0.7f * k, i + 0.1f * k, 0.0f, 1.0f), false);
    }
    type.boneCount = static_cast<std::uint32_t>(bones.size()) - type.firstBone;
    const XMFLOAT4 sphere{ 0.0f, 4.0f, 0.0f, 5.0f };

    int result = 0;
    float lastReach = 0.0f;
    for (const float strength : { 0.0f, 0.3f, 1.0f, 100.0f }) {
        const float gust = 0.5f, reach = WindPoseReach({ &type, 1u }, bones, sphere, strength, gust);
        float farthest = 0.0f;
        for (int sample = 0; sample < 200000; ++sample) {
            const std::uint32_t joint = type.firstBone + static_cast<std::uint32_t>(random() % type.boneCount);
            const XMVECTOR bind = XMVectorAdd(XMVectorSet(sphere.x, sphere.y, sphere.z, 1.0f), XMVectorScale(direction(), sphere.w));
            // Half of the samples turn everything the same way, which moves a point the farthest.
            const bool same = sample % 2 == 0;
            const XMVECTOR common = direction();
            XMVECTOR point = bind;
            for (std::uint32_t at = joint; at != kInvalidSimulationGroup; at = bones[at].parentEntry) {
                const auto& bone = bones[at];
                const float forcing = bone.influence * strength * (1.0f + gust), swing = bone.parallelAmplitude * 1.65f;
                const XMVECTOR axis = same ? common : direction();
                const float drag = 1.25f * (bone.meanBend + swing) * forcing, lateral = swing * bone.perpendicularRatio * forcing;
                const float bend = std::hypot(drag, lateral), shrink = bend > bone.maximumAngle ? bone.maximumAngle / bend : 1.0f;
                const float torsion = (std::min)(swing * bone.torsionRatio * forcing, bone.maximumAngle);
                const auto turn = [&](FXMVECTOR about, float angle) {
                    point = XMVectorAdd(pivots[at], XMVector3Rotate(XMVectorSubtract(point, pivots[at]), XMQuaternionRotationAxis(about, angle)));
                };
                turn(axis, drag * shrink);
                turn(same ? axis : direction(), lateral * shrink);
                turn(same ? axis : direction(), torsion);
            }
            farthest = (std::max)(farthest, XMVectorGetX(XMVector3Length(XMVectorSubtract(point, bind))));
        }
        std::printf("strength %g: moved up to %.3f, reach %.3f\n", strength, farthest, reach);
        if (reach < farthest - 1e-4f || (strength == 0.0f && reach != 0.0f)) {
            std::printf("BUG reach: expected at least %g at strength %g, got %g\n", farthest, strength, reach);
            result = 1;
        }
        if (reach < lastReach) return 2;
        lastReach = reach;
    }
    if (result == 0) std::puts("PASS reach");
    return result;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 2) {
        std::puts("usage: screen6_WindField screen-3|screen-4|reach");
        return 2;
    }
    if (std::strcmp(argv[1], "reach") == 0) return Reach();
    Microsoft::WRL::ComPtr<IDXGIFactory6> factory;
    Microsoft::WRL::ComPtr<IDXGIAdapter> warp;
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))) || FAILED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)))) {
        std::puts("SKIP: no WARP adapter");
        return 77;
    }
    rhi::DeviceCreateInfo create{};
    create.backend = rhi::Backend::D3D12;
    create.nativeAdapter = warp.Get();
    create.framesInFlight = 2;
    rhi::DevicePtr device;
    SETUP(!rhi::Failed(rhi::CreateD3D12Device(create, device)) && device);
    int result = 2;
    try {
        org::runtime::InitializeRuntimeDevice(device.Get());
        // The wind buffers stage their writes here; nothing flushes them, so no upload service is needed.
        const auto uploads = org::runtime::CreateDefaultUploadPolicyService(nullptr);
        org::runtime::SetActiveUploadPolicyService(uploads.get());
        if (std::strcmp(argv[1], "screen-3") == 0) result = StaleField();
        else if (std::strcmp(argv[1], "screen-4") == 0) result = RestartedClock();
        org::runtime::SetActiveUploadPolicyService(nullptr);
    } catch (const std::exception& error) {
        std::printf("SETUP FAILED: %s\n", error.what());
    }
    // The verdict is known; static destruction in this order isn't what is tested.
    std::fflush(nullptr);
    std::_Exit(result);
}
