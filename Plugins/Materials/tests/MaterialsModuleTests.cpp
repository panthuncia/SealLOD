// The materials module's exports (MaterialsModule.h; plan OP6b.3) on a WARP device, built into graphs by a GraphHost:
// - each classification instance's surface planes are provided at the host's render extent, under the module's names or the
//   host's bound names;
// - rebuilds at one extent get the same objects (a host's epoch graphs share one surface), another extent new ones;
// - the lookup tables come from the host's texture service once, with each table's size and contents;
// - without an extent, a build fails naming a Frame export;
// - each instance's classification buffers are published families: their resolvers bind versions sized for ModuleOptions'
//   initialBins, EnsureBinCapacity grows them by doubling with one new version each, and their pixel list and total are made for
//   each graph at the extent.
// - the program storage is exported by resolvers; a host family joins its group and one PostProgramStorage publishes it with
//   the module's families; GrowRecordPool binds a pool of the words asked.
#include <Materials/Materials.h>
#include <Materials/MaterialsModule.h>
#include <Materials/MaterialInstanceData.h>
#include <Materials/SurfaceContract.h>
#include <OpenRenderGraph/GraphHost.h>
#include <OpenRenderGraph/Runtime.h>
#include <ORGModuleServices/Modules/DefaultModuleHost.h>
#include <ORGModuleServices/Modules/DefaultPublicationService.h>
#include <Materials/MaterialEvaluation.h>
#include <Resources/Buffers/Buffer.h>
#include <ORGModuleServices/Modules/TextureService.h>
#include <Render/RenderGraph/ModuleBindings.h>
#include <Render/Runtime/ITaskService.h>
#include <Resources/PixelBuffer.h>

#include <directx/d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <chrono>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

#define CHECK(...) do { if (!(__VA_ARGS__)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #__VA_ARGS__); return __LINE__; } } while (false)

// Every task on the calling thread.
class InlineTaskService final : public org::runtime::ITaskService {
    struct Scope final : org::runtime::ITaskScope {
        void Cancel() noexcept override {}
        void Wait() override {}
        void CancelAndWait() override {}
        bool Idle() const noexcept override { return true; }  // every task runs inside Submit
    };
public:
    void ParallelFor(std::string_view, size_t count, std::function<void(size_t)> func) override { for (size_t i = 0; i < count; ++i) func(i); }
    void ParallelForLimited(std::string_view, size_t count, size_t, std::function<void(size_t)> func) override { for (size_t i = 0; i < count; ++i) func(i); }
    std::shared_ptr<org::runtime::ITaskScope> CreateScope(std::string_view) override { return std::make_shared<Scope>(); }
    bool Submit(const std::shared_ptr<org::runtime::ITaskScope>&, org::runtime::TaskPriority, std::string_view, std::function<void()>&& func) override {
        func();
        return true;
    }
    bool ScheduleAfter(const std::shared_ptr<org::runtime::ITaskScope>&, std::chrono::steady_clock::duration delay, org::runtime::TaskPriority,
        std::string_view, std::function<void()>&& func) override {
        std::this_thread::sleep_for(delay);
        func();
        return true;
    }
};

// A texture service that records what it was asked for and makes unmaterialized textures of that size.
class RecordingTextureService final : public org::modules::ITextureService {
public:
    std::shared_ptr<org::Resource> CreateResidentTexture(const org::modules::ResidentTextureDesc& desc) override {
        asked.push_back({ desc.name, desc.width, desc.height, desc.channels, desc.texels.size() });
        org::TextureDescription texture;
        texture.contentLifetime = rhi::ContentLifetime::Persistent;
        texture.channels = static_cast<uint16_t>(desc.channels);
        texture.format = desc.format;
        texture.hasSRV = true;
        texture.srvFormat = desc.format;
        texture.imageDimensions.push_back(org::ImageDimensions{ desc.width, desc.height, 0, 0 });
        auto made = org::PixelBuffer::CreateSharedUnmaterialized(texture);
        made->SetName(desc.name);
        return made;
    }
    struct Asked { std::string name; uint32_t width, height, channels; size_t bytes; };
    std::vector<Asked> asked;
};

std::shared_ptr<org::Resource> Registered(org::GraphHost& host, const std::string& name) {
    org::RenderGraph* graph = host.Graph();
    return graph ? graph->RequestCurrentResource(org::ResourceIdentifier{ name }, true) : nullptr;
}

int TestExports(rhi::Device device, const std::shared_ptr<org::Runtime>& runtime) {
    RecordingTextureService textures;
    org::modules::DefaultModuleHost moduleHost;
    moduleHost.Provide<org::modules::ITextureService>(&textures);
    auto& publication = moduleHost.EnablePublication({ .uploads = runtime->Uploads() });
    auto module = materials::Module::Create(&moduleHost, { .classifications = { "Main", "RayHits" }, .initialBins = 64 });
    CHECK(module->BinCapacity() == 64);

    // The tables: asked for once, each with its whole contents.
    const auto tables = materials::LookupTables();
    CHECK(textures.asked.size() == tables.size());
    for (size_t i = 0; i < tables.size(); ++i) {
        const auto& asked = textures.asked[i];
        CHECK(asked.width == tables[i].width && asked.height == tables[i].height && asked.channels == tables[i].channels);
        CHECK(asked.bytes == size_t(tables[i].width) * tables[i].height * tables[i].channels * sizeof(float));
    }

    // The main classification read by the module's names, the ray hits' bound to host names.
    org::ModuleBindings bindings;
    for (const materials::surface::Target& target : materials::surface::Targets())
        if (materials::surface::IsFrameTarget(target))
            bindings.resources[module->SurfaceExport(1, target)] = "host.hits/" + std::string(target.exportPlane);
    for (const std::string_view name : { materials::evaluation::res::PixelList, materials::evaluation::res::TotalPixelCount })
        bindings.resources[module->ClassificationExport(1, name)] = "host.hits/" + std::string(name);
    CHECK(module->ClassificationExport(0, materials::evaluation::res::PixelList) == materials::evaluation::res::PixelList);
    CHECK(module->ClassificationExport(1, materials::evaluation::res::PixelList) == "Materials::RayHits::Evaluation::PixelList");
    // The shaders read both classifications' buffers by one slot, which no export is.
    CHECK(materials::evaluation::SlotName(materials::evaluation::res::PixelList) == "Materials::Slot::Evaluation::PixelList");
    const auto surfaceName = [&](size_t classification, const materials::surface::Target& target) {
        return classification == 0 ? module->SurfaceExport(0, target) : "host.hits/" + std::string(target.exportPlane);
    };

    {
        org::GraphHost host({ .runtime = runtime });
        host.AddExtension("Materials", org::modules::facade::ExtensionFactory(module), {}, bindings);
        uint64_t frames = 0;
        const auto frame = [&] {
            publication.AcceptPublished();
            host.ExecuteFrame(nullptr, [](org::RenderGraph&) {});
            const bool idle = device.WaitIdle() == rhi::Result::Ok;
            publication.FramesCompleted(++frames);
            return idle;
        };
        // The bytes of the version a classification buffer's resolver binds now.
        const auto boundBytes = [&](size_t classification, materials::BinBuffer buffer) -> size_t {
            const auto resolver = module->BinResolver(classification, buffer);
            const auto resolved = resolver ? resolver->Resolve() : std::vector<std::shared_ptr<org::Resource>>{};
            const auto* bound = resolved.empty() ? nullptr : dynamic_cast<org::Buffer*>(resolved.front().get());
            return bound ? bound->GetSize() : 0;
        };
        // Frames until every buffer of both instances binds a version for `bins` (versions build off the frame thread).
        const auto bindsBins = [&](uint32_t bins) {
            for (int attempt = 0; attempt < 200; ++attempt) {
                bool all = true;
                for (size_t classification = 0; classification < 2; ++classification) {
                    for (uint32_t b = 0; b < uint32_t(materials::BinBuffer::Count); ++b) {
                        const auto buffer = materials::BinBuffer(b);
                        const bool blocks = buffer == materials::BinBuffer::BlockSums || buffer == materials::BinBuffer::ScannedBlockSums;
                        const size_t stride = buffer == materials::BinBuffer::Commands ? materials::evaluation::kCommandStride : 4u;
                        const size_t elements = blocks ? 2u * materials::evaluation::BlockCount(bins) : bins;
                        all &= boundBytes(classification, buffer) == elements * stride;
                    }
                }
                if (all) return true;
                if (!frame()) return false;
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            return false;
        };
        // No extent: the build fails naming a Frame export.
        std::vector<std::string> failures;
        host.SetEpochFailedCallback([&](const org::GraphHost::EpochFailure& failure) { failures.push_back(failure.error); });
        try { (void)frame(); } catch (const std::exception&) {} // with no graph at all, the frame throws too
        host.PollEpochFailures();
        // The export it names is one of the Frame exports (a surface plane, a pixel list or total), whichever the graph checks first.
        CHECK(failures.size() == 1 && failures.front().find("is not registered") != std::string::npos
            && (failures.front().find("::Surface::") != std::string::npos || failures.front().find("PixelList") != std::string::npos
                || failures.front().find("TotalPixelCount") != std::string::npos));

        host.SetRenderExtent({ 64, 32 });
        host.RequestRebuild("materials module test");
        CHECK(frame());
        std::vector<std::shared_ptr<org::Resource>> first;
        for (size_t classification = 0; classification < 2; ++classification) {
            for (const materials::surface::Target& target : materials::surface::Targets()) {
                if (!materials::surface::IsFrameTarget(target)) continue;  // the program buffers
                auto resource = Registered(host, surfaceName(classification, target));
                CHECK(resource != nullptr);
                if (auto* texture = dynamic_cast<org::PixelBuffer*>(resource.get()))
                    CHECK(texture->GetWidth() == 64 && texture->GetHeight() == 32);
                first.push_back(std::move(resource));
            }
        }
        // The two classifications' planes are distinct objects.
        for (size_t i = 0; i < first.size(); ++i)
            for (size_t j = i + 1; j < first.size(); ++j) CHECK(first[i] != first[j]);
        for (const materials::LookupTable& table : tables) CHECK(Registered(host, std::string(table.name)) != nullptr);
        const auto table0 = Registered(host, std::string(tables.front().name));

        // The classification buffers: versions for 64 bins, then one growth to 128 (doubling) for 100.
        CHECK(bindsBins(64));
        CHECK(module->EnsureBinCapacity(40) == 64);
        CHECK(module->EnsureBinCapacity(100) == 128 && module->BinCapacity() == 128);
        CHECK(bindsBins(128));

        // The program storage: a host family joins the group, one PostProgramStorage publishes it with the module's seven, and the
        // record pool grows through a new version of the size asked.
        const auto binds = [&](materials::ProgramBuffer buffer, const std::shared_ptr<org::IResourceResolver>& given, size_t bytes) {
            const auto resolver = given ? given : module->ProgramResolver(buffer);
            for (int attempt = 0; attempt < 200; ++attempt) {
                const auto resolved = resolver ? resolver->Resolve() : std::vector<std::shared_ptr<org::Resource>>{};
                const auto* bound = resolved.empty() ? nullptr : dynamic_cast<org::Buffer*>(resolved.front().get());
                if (bound && bound->GetSize() == bytes) return true;
                if (!frame()) return false;
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            return false;
        };
        for (uint32_t b = 0; b < uint32_t(materials::ProgramBuffer::Count); ++b) CHECK(module->ProgramResolver(materials::ProgramBuffer(b)) != nullptr);
        const auto hostFamily = module->RegisterProgramHostFamily({ .name = "Host::RowRecords", .elementStride = 16,
            .growth = org::services::GrowthPolicy::Doubling(16) });
        const auto hostResolver = publication.Resolver(hostFamily);
        materials::ProgramStorage storage;
        storage.rows.resize(100);
        storage.constants.resize(3);
        org::modules::BufferIntent hostIntent;
        hostIntent.elementCount = 20;
        hostIntent.image.resize(20 * 16);
        const std::vector<uint32_t> recordWords(300, 1u);
        module->PostProgramStorage(storage, recordWords, { { hostFamily, std::move(hostIntent) } });
        CHECK(binds(materials::ProgramBuffer::Rows, nullptr, 128 * sizeof(materials::MaterialInstanceRow)));
        CHECK(binds(materials::ProgramBuffer::BinRecordWords, nullptr, 512 * sizeof(uint32_t)));
        CHECK(binds(materials::ProgramBuffer::Rows, hostResolver, 32 * 16));
        CHECK(module->RecordPoolWords() == materials::surface::kRecordPoolInitialWords);
        CHECK(binds(materials::ProgramBuffer::RecordPool, nullptr, size_t(materials::surface::kRecordPoolInitialWords) * 4));
        module->GrowRecordPool(materials::surface::kRecordPoolInitialWords * 2);
        CHECK(module->RecordPoolWords() == materials::surface::kRecordPoolInitialWords * 2);
        CHECK(binds(materials::ProgramBuffer::RecordPool, nullptr, size_t(materials::surface::kRecordPoolInitialWords) * 8));
        // The pixel list and total, at the extent, by the module's names and the bound ones.
        std::shared_ptr<org::Resource> pixelLists[2];
        for (size_t classification = 0; classification < 2; ++classification) {
            const auto name = [&](std::string_view res) {
                return classification == 0 ? std::string(res) : "host.hits/" + std::string(res);
            };
            pixelLists[classification] = Registered(host, name(materials::evaluation::res::PixelList));
            const auto* list = dynamic_cast<org::Buffer*>(pixelLists[classification].get());
            CHECK(list && list->GetSize() == size_t(64) * 32 * materials::evaluation::kPixelRefStride);
            const auto* total = dynamic_cast<org::Buffer*>(Registered(host, name(materials::evaluation::res::TotalPixelCount)).get());
            CHECK(total && total->GetSize() == sizeof(uint32_t));
        }
        CHECK(pixelLists[0] != pixelLists[1]);

        // A rebuild at the same extent: the same objects.
        host.RequestRebuild("materials module test");
        CHECK(frame());
        size_t index = 0;
        for (size_t classification = 0; classification < 2; ++classification)
            for (const materials::surface::Target& target : materials::surface::Targets())
                if (materials::surface::IsFrameTarget(target)) CHECK(Registered(host, surfaceName(classification, target)) == first[index++]);

        // The pixel list is made for each graph.
        CHECK(Registered(host, std::string(materials::evaluation::res::PixelList)) != pixelLists[0]);

        // Another extent: new planes of that size; the tables stay, made once.
        host.SetRenderExtent({ 32, 16 });
        host.RequestRebuild("materials module test");
        CHECK(frame());
        index = 0;
        for (size_t classification = 0; classification < 2; ++classification) {
            for (const materials::surface::Target& target : materials::surface::Targets()) {
                if (!materials::surface::IsFrameTarget(target)) continue;
                auto resource = Registered(host, surfaceName(classification, target));
                CHECK(resource && resource != first[index++]);
                if (auto* texture = dynamic_cast<org::PixelBuffer*>(resource.get()))
                    CHECK(texture->GetWidth() == 32 && texture->GetHeight() == 16);
            }
        }
        CHECK(Registered(host, std::string(tables.front().name)) == table0);
        CHECK(textures.asked.size() == tables.size());
        host.PollEpochFailures();
        CHECK(failures.size() == 1);
    }
    CHECK(device.WaitIdle() == rhi::Result::Ok);
    return 0;
}

} // namespace

int main() {
    Microsoft::WRL::ComPtr<IDXGIFactory6> factory;
    Microsoft::WRL::ComPtr<IDXGIAdapter> warp;
    CHECK(SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))));
    CHECK(SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))));
    rhi::DeviceCreateInfo create{};
    create.backend = rhi::Backend::D3D12;
    create.nativeAdapter = warp.Get();
    create.framesInFlight = 2;
    rhi::DevicePtr device;
    CHECK(!rhi::Failed(rhi::CreateD3D12Device(create, device)) && device);
    int failure = 0;
    {
        auto runtime = org::Runtime::Create({ .device = device.Get(), .backend = rhi::Backend::D3D12,
            .tasks = std::make_shared<InlineTaskService>() });
        failure = TestExports(device.Get(), runtime);
    }
    if (!failure) std::puts("PASS: MaterialsModuleTests");
    return failure;
}
