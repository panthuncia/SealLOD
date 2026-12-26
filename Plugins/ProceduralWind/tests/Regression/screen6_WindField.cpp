// Review 2026-12-26, round 6, area screen: the wind frame state (Wind::FrameState) the grass, hair and tree shaders read, as the module's
// own per-graph resources publish it. A WARP device, a few small buffers and no GPU work. The argument names the finding; ctest runs each
// in a process of its own.
//   screen-3  A world whose wind cache cannot be loaded keeps the previous world's wind field.
//   screen-4  A new graph's wind clock starts at zero again.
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

} // namespace

int main(int argc, char** argv)
{
    if (argc != 2) {
        std::puts("usage: screen6_WindField screen-3|screen-4");
        return 2;
    }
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
