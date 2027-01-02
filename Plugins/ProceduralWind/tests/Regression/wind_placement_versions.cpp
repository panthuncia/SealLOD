// The scene publishes each version of its placement buffers in a buffer of its own, and a graph runs on for thousands of frames without
// being built again. Every wind pass has to read the version its frame has: a pass that kept the version it was declared with took the
// skeletons' slot transforms from stale rows, and bent the trees the wrong way until the graph was next built.
//
// The graph's own frames on a WARP device. One pass declares its views as every pass of the module does (DeclareWindTransientViews), and
// records the descriptor index its shader would get. The scene has no placement buffer at first, and then a new one every few frames.
// Returns 0: passed, 1: the bug, 2: a control or the setup failed, 77: no WARP adapter.

// DeclareWindTransientViews is in the module's translation unit, in an anonymous namespace.
#include "../../src/ProceduralWindExtension.cpp"

#include "OpenRenderGraph/GraphHost.h"
#include "OpenRenderGraph/Runtime.h"
#include "TestTaskService.h"

#include <rhi.h>

#include <dxgi1_6.h>
#include <wrl/client.h>

#include <cstdio>
#include <exception>

namespace {

using namespace br::wind;
using TableBuffer = WindStructuredBuffer<std::uint32_t>;

#define SETUP(condition) do { if (!(condition)) { std::printf("SETUP FAILED line %d: %s\n", __LINE__, #condition); return 2; } } while (false)

// One published buffer, another with every version; none before the first.
struct VersionResolver final : org::ClonableResolver<VersionResolver> {
    struct State { std::shared_ptr<org::Resource> current; };
    std::shared_ptr<State> state = std::make_shared<State>();
    std::vector<std::shared_ptr<org::Resource>> Resolve() const override { return *CaptureDeclarationState()->resources; }
    std::shared_ptr<const org::ResolverDeclarationState> CaptureDeclarationState() const override {
        auto captured = std::make_shared<org::ResolverDeclarationState>();
        captured->tracked = true;
        captured->dependencyIdentity = state;
        org::ResolverResourceList resources;
        if (state->current) resources.push_back(state->current);
        captured->resourceSetIdentity = { state->current ? state->current->GetGlobalResourceID() : 0u, resources.size() };
        captured->resources = std::make_shared<const org::ResolverResourceList>(std::move(resources));
        return captured;
    }
};

struct ReadBindings { org::DeclaredViewToken view; bool hasView = false; };
struct ReadFrame { std::uint32_t* index = nullptr; std::uint32_t frame = 0u; };

// kNoView: the pass had no view of the placements, and would dispatch nothing that reads them.
constexpr std::uint32_t kNoView = UINT32_MAX;

class ReadPass final : public org::TypedRenderGraphPass<ReadPass, ReadFrame, ReadBindings>, public org::IDynamicDeclaredResources {
public:
    ReadPass(std::shared_ptr<WindSharedResources> wind, bool byName) : m_wind(std::move(wind)), m_byName(byName) {}
    ReadBindings Declare(org::PassBuilder& builder) {
        ReadBindings bindings;
        if (m_byName) {
            const auto use = builder.ShaderResource(org::ResourceIdentifier{ kWindInSkinnedPlacements });
            bindings.hasView = use.views.size() == 1u;
            if (bindings.hasView) bindings.view = use.views.front();
        } else {
            const auto views = DeclareWindTransientViews(builder, *m_wind);
            bindings = { views.placements, views.hasPlacements };
        }
        m_declared = m_wind->Declared(bindings.hasView, true);
        return bindings;
    }
    void Initialize() {}
    bool DeclaredResourcesChanged() const override { return m_declared != m_wind->Declared(); }
    void Revision(std::vector<std::uint64_t>& out) const { out.push_back(frame); }
    ReadFrame Prepare(const ReadBindings&, const org::PassPrepareContext&) const { return { &index, frame }; }
    static void Record(const ReadBindings& bindings, const ReadFrame& data, org::PassRecordContext& recording) {
        *data.index = bindings.hasView ? recording.Index(bindings.view) : kNoView;
    }
    mutable std::uint32_t index = kNoView;
    std::uint32_t frame = 0u;

private:
    std::shared_ptr<WindSharedResources> m_wind;
    WindSharedResources::DeclaredState m_declared{};
    bool m_byName = false;
};

struct NamedPass { std::string name; std::shared_ptr<ReadPass> pass; };

class TestExtension final : public org::IRenderGraphExtension {
public:
    TestExtension(std::vector<std::pair<std::string, std::shared_ptr<org::Resource>>> resources,
        std::vector<std::pair<std::string, std::shared_ptr<VersionResolver>>> resolvers, std::vector<NamedPass> passes)
        : m_resources(std::move(resources)), m_resolvers(std::move(resolvers)), m_passes(std::move(passes)) {}
    void PrepareForBuild(org::RenderGraph& graph) override {
        for (const auto& [name, resource] : m_resources) graph.RegisterResource(name, resource);
        for (const auto& [name, resolver] : m_resolvers) graph.RegisterResolver(name, resolver);
    }
    void GatherStructuralPasses(org::RenderGraph&, std::vector<org::ExternalPassDesc>& out) override {
        for (const auto& [name, pass] : m_passes) out.push_back(org::ExternalPassDesc::Render(name, pass));
    }

private:
    std::vector<std::pair<std::string, std::shared_ptr<org::Resource>>> m_resources;
    std::vector<std::pair<std::string, std::shared_ptr<VersionResolver>>> m_resolvers;
    std::vector<NamedPass> m_passes;
};

int Run(rhi::Device device, const std::shared_ptr<org::Runtime>& runtime)
{
    org::GraphHost graphHost({ .runtime = runtime });
    const auto table = [](const char* name, bool writable = false) { return TableBuffer::CreateShared(4u, name, writable); };
    // A wind of no skeletons, as the first graph of a scene finds it.
    const auto wind = std::make_shared<WindSharedResources>(std::make_shared<ProceduralWindRuntime>(),
        std::make_shared<const ProceduralWindExtension::PassHost>());
    const std::vector<std::shared_ptr<TableBuffer>> versions{ table("placements 0"), table("placements 1"), table("placements 2"),
        table("placements 3"), table("placements 4") };
    const auto placements = std::make_shared<VersionResolver>();

    // The control declares nothing but the published name.
    const std::vector<NamedPass> passes{ { "Control", std::make_shared<ReadPass>(wind, true) }, { "Module", std::make_shared<ReadPass>(wind, false) } };
    std::vector<std::pair<std::string, std::shared_ptr<org::Resource>>> resources{
        { kWindInSkinningInstances, table("skinning", true) }, { kWindInBonePalette, table("bones", true) },
        { kWindInInverseSkinPalette, table("inverse skin", true) }, { kWindInInverseBindMatrices, table("inverse bind") } };
    const std::vector<std::pair<std::string, std::shared_ptr<VersionResolver>>> resolvers{ { kWindInSkinnedPlacements, placements } };
    graphHost.AddExtension("test.wind", [=] { return std::make_unique<TestExtension>(resources, resolvers, passes); });

    constexpr std::uint32_t kFramesPerVersion = 3u;
    const auto versionOf = [&](std::uint32_t index) {
        for (std::size_t v = 0; v < versions.size(); ++v) if (versions[v]->GetSRVInfo(0).slot.index == index) return static_cast<int>(v);
        return -1;
    };
    int result = 0;
    for (std::uint32_t frame = 0; frame < (versions.size() + 1u) * kFramesPerVersion; ++frame) {
        const int current = static_cast<int>(frame / kFramesPerVersion) - 1;
        if (current >= 0) {
            placements->state->current = versions[current];
            wind->skinnedPlacements = versions[current]; // as UpdateTypes takes it from the frame's scene
        }
        for (const auto& [passName, pass] : passes) { pass->frame = frame; pass->index = kNoView; }
        graphHost.ExecuteFrame(nullptr, [](org::RenderGraph&) {});
        SETUP(device.WaitIdle() == rhi::Result::Ok);
        const int control = versionOf(passes[0].pass->index), module = versionOf(passes[1].pass->index);
        if (control != current) {
            std::printf("CONTROL broken: frame %u reads version %d, the scene has %d (-1: none)\n", frame, control, current);
            return 2;
        }
        if (module != current) {
            std::printf("BUG: in frame %u the wind reads the placements' version %d, the scene has %d (-1: none)\n", frame, module, current);
            result = 1;
        }
    }
    if (result == 0) std::puts("PASS wind_placement_versions");
    return result;
}

} // namespace

int main()
{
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
        const auto runtime = org::Runtime::Create({ .device = device.Get(), .backend = rhi::Backend::D3D12,
            .tasks = std::make_shared<org::test::TestTaskService>(2) });
        result = Run(device.Get(), runtime);
    } catch (const std::exception& error) {
        std::printf("SETUP FAILED: %s\n", error.what());
    }
    // The verdict is known; static destruction in this order isn't what is tested.
    std::fflush(nullptr);
    std::_Exit(result);
}
