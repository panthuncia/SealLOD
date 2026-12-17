#pragma once
// The materials module as a graph module (BasicRenderer docs/material/Module_Resource_Ownership.md §4; plan OP6b.3): the
// resources it makes and exports, by lifetime class.
//   - Frame: each classification instance's surface (SurfaceContract.h's planes but the record pool and cursor), made at the
//     build's render extent and kept while the extent stays, so every graph of one extent (a host's epochs) shares one set.
//     Each instance's pixel list (one PixelRef per pixel of the extent) and pixel total, made for each graph.
//   - Persistent: the closure lookup tables (Materials.h res::Slab::*), made once through the host's texture service
//     (org::modules::ITextureService) with their contents.
//   - Published: each instance's bin-sized classification buffers (pixel counts, offsets, write cursors, record bases, block
//     sums, commands), buffer families of the host's publication service (org::modules::IModulePublicationService), all in one
//     group. They start at ModuleOptions::initialBins and grow by a new version (EnsureBinCapacity), never in place.
//     The program storage (ProgramRuntime's tables: instance rows, constants, spans, dynamic offsets and records, instance
//     records) and the per-bin record words, in a group of their own that the host may join families of its own to
//     (RegisterProgramHostFamily), posted together (PostProgramStorage). The record pool (GPU-written, grown from the demand the
//     host reads back: GrowRecordPool), its cursor and the footprint words (GPU-modified), each a family of its own.
// The host adds the module's extension to every graph that reads them (ExtensionFactory) and binds the export names to its
// own, or reads them by the module's names. The module adds no passes yet: the host builds the classification and evaluation
// passes (MaterialEvaluation.h), which declare the exports by the host's names. The module's shaders read a surface plane by its
// classification-neutral slot (Materials::Slot::*, surface::SlotName), which every pass maps to its own classification's plane,
// and the other exports by the primary classification's names (Materials::Programs::*, Materials::Evaluation::*): a host that
// binds an export to a name of its own gets the export name as a shader slot alias, and a pass that declares another resource for
// one (another classification's buffer) names it under the export name.
#include <cstddef>
#include <span>
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <Materials/ProgramRuntime.h>
#include <Materials/SurfaceContract.h>
#include <ORGModuleServices/Facade/Module.h>
#include <ORGModuleServices/FrameTransients.h>
#include <ORGModuleServices/Modules/PublicationService.h>

namespace org::modules { class IModuleHost; }
namespace org { class Resource; class IResourceResolver; }

namespace materials {

inline constexpr std::string_view kModuleName = "Materials";

struct ModuleOptions {
    // The classification instances the host runs, the primary first: one over the visibility buffer, and any other over its
    // own samples (BasicRenderer's reflection hits). Each has a surface of its own. A name is one segment: no "::", no dots.
    std::vector<std::string> classifications{ "Main" };
    // The bins the classification buffers hold at first; EnsureBinCapacity grows them.
    uint32_t initialBins = 256;
    // Non-zero: every program storage table starts at this many elements instead of its own capacity (a test of growth).
    uint64_t minimumTableCapacity = 0;
    // The bytes a pixel of the host's identity records takes (the Records plane, SurfaceContract.h): the host's identity hook
    // writes them (OD22). A host without identity keeps the default.
    uint32_t surfaceRecordStride = 4u;
};

// The program storage and feedback buffers' export names (the host's shaders read them by these names).
namespace programs::res {
    inline constexpr std::string_view Rows = "Materials::Programs::Rows";                     // MaterialInstanceRow per instance row
    inline constexpr std::string_view Constants = "Materials::Programs::Constants";           // the constant pool, 16 bytes a row
    inline constexpr std::string_view Spans = "Materials::Programs::Spans";                   // MaterialBindingSpanEntry per role
    inline constexpr std::string_view DynamicOffsets = "Materials::Programs::DynamicOffsets"; // uint per instance row
    inline constexpr std::string_view Dynamic = "Materials::Programs::Dynamic";               // dynamic and per-instance records
    inline constexpr std::string_view InstanceRecords = "Materials::Programs::InstanceRecords"; // the (object, program) table
    inline constexpr std::string_view Footprints = "Materials::Programs::Footprints";         // footprint feedback words
    inline constexpr std::string_view ComposePlans = "Materials::Programs::ComposePlans";     // the compose pass's plan table (ComposePlans.h)
} // namespace programs::res

// The program storage and feedback buffers. The first eight are one group (PostProgramStorage); the last three are posted on
// their own.
enum class ProgramBuffer : uint32_t {
    Rows, Constants, Spans, DynamicOffsets, Dynamic, InstanceRecords, ComposePlans, BinRecordWords, // the group
    Footprints, RecordPool, RecordCursor,                                             // GPU-modified, GPU-written, GPU-modified
    Count
};
// Its export name: programs::res, evaluation::res::BinRecordWords, or the primary surface export of the pool and cursor
// (Materials::Surface::RecordPool, RecordCursor).
std::string ProgramBufferExportName(ProgramBuffer buffer);

// A classification instance's bin-sized buffers (evaluation::res names, Materials.h).
enum class BinBuffer : uint32_t { PixelCounts, Offsets, WriteCursors, RecordBases, BlockSums, ScannedBlockSums, Commands, Count };
std::string_view BinBufferName(BinBuffer buffer); // its evaluation::res name

// A classification's export name for one of its buffers (an evaluation::res name): the name itself for the primary,
// "Materials::<classification>::Evaluation::<leaf>" for any other.
std::string ClassificationExportName(std::string_view classification, bool primary, std::string_view resName);

class Module final : public org::modules::facade::Module {
public:
    // Makes the lookup tables through the host's texture service, on the calling thread (the host's thread that may upload).
    // Without the service they are not made, and a build that reads them fails naming the export.
    Module(org::modules::IModuleHost* host, ModuleOptions options);
    static std::shared_ptr<Module> Create(org::modules::IModuleHost* host, ModuleOptions options = {}) {
        return std::make_shared<Module>(host, std::move(options));
    }

    const ModuleOptions& Options() const noexcept { return m_options; }
    // A classification's export name for a surface plane (surface::ExportName).
    std::string SurfaceExport(size_t classification, const surface::Target& target) const {
        return surface::ExportName(m_options.classifications.at(classification), classification == 0, target);
    }

    // A classification's export name for one of its buffers (ClassificationExportName).
    std::string ClassificationExport(size_t classification, std::string_view resName) const {
        return ClassificationExportName(m_options.classifications.at(classification), classification == 0, resName);
    }

    // The surfaces' planes, which the graphs of several epochs use within a frame: a host that adopts frame placements asks here
    // for their versions at a new one (FrameTransients::MakeVersions). Any thread.
    org::services::FrameTransients& Transients() noexcept { return m_transients; }

    // The bins every posted version of the classification buffers holds. Any thread.
    uint32_t BinCapacity() const;
    // Any thread: grows the classification buffers of every instance to hold `bins` (doubling), each as a new version of one
    // group post, so frames bind either all old or all new ones; contents are not kept (the GPU rewrites them each frame).
    // Returns the capacity. Without the publication service nothing is posted and the capacity stays 0.
    uint32_t EnsureBinCapacity(uint32_t bins);
    // A classification buffer's resolver (the newest published version, as frames bind it); null without the service.
    std::shared_ptr<org::IResourceResolver> BinResolver(size_t classification, BinBuffer buffer) const;

    // Program storage and feedback. Without the publication service there are none: the calls do nothing and the resolvers are
    // null. One thread posts (the host's program table).
    using FamilyId = org::modules::IModulePublicationService::FamilyId;
    using Intents = std::vector<std::pair<FamilyId, org::modules::BufferIntent>>;
    // A family of the host's joins the program storage group: its intents, given to PostProgramStorage, are posted in the same
    // group post, so a frame binds a version of it from the same post as the storage it names rows of. 0 without the service.
    FamilyId RegisterProgramHostFamily(org::modules::BufferFamilyDesc desc);
    // One group post: the runtime's storage, the per-bin record words, and the host's families' intents. An empty table is
    // posted as one zeroed element.
    void PostProgramStorage(const ProgramStorage& storage, std::span<const uint32_t> binRecordWords, Intents hostIntents);
    // The record pool's posted words; GrowRecordPool posts a new version of `words` (no contents: the GPU rewrites the records
    // each frame).
    uint32_t RecordPoolWords() const;
    void GrowRecordPool(uint32_t words);
    // The footprint words, `words` long, each `value`: a new version (it grows with the instance rows).
    void PostFootprints(uint32_t words, uint32_t value);
    std::shared_ptr<org::IResourceResolver> ProgramResolver(ProgramBuffer buffer) const;

    void Describe(org::modules::facade::ManifestBuilder& manifest) override;
    void ProvideExports(org::modules::facade::ExportSetup& exports) override;
    void AddPasses(org::modules::facade::PassList&) override {}

private:
    struct Surface {
        org::RenderGraph::RenderExtent extent{};
        std::vector<std::pair<std::string, std::shared_ptr<org::VersionedResource>>> planes; // export name, plane
    };

    void PostBins(uint32_t bins); // under m_binMutex

    ModuleOptions m_options;
    org::modules::IModulePublicationService* m_publication = nullptr;
    org::modules::IModulePublicationService::GroupId m_binGroup = org::modules::IModulePublicationService::kNoGroup;
    struct BinFamilies {
        org::modules::IModulePublicationService::FamilyId family[size_t(BinBuffer::Count)]{};
        std::shared_ptr<org::IResourceResolver> resolver[size_t(BinBuffer::Count)];
    };
    std::vector<BinFamilies> m_bins; // per classification
    org::modules::IModulePublicationService::GroupId m_programGroup = org::modules::IModulePublicationService::kNoGroup;
    FamilyId m_programFamilies[size_t(ProgramBuffer::Count)]{};
    std::shared_ptr<org::IResourceResolver> m_programResolvers[size_t(ProgramBuffer::Count)];
    std::atomic<uint32_t> m_recordPoolWords{ 0 };
    mutable std::mutex m_binMutex;
    uint32_t m_binCapacity = 0; // under m_binMutex
    std::vector<std::pair<std::string, std::shared_ptr<org::Resource>>> m_tables; // export name, table
    std::mutex m_mutex; // graphs build on the host's build threads
    std::vector<Surface> m_surfaces; // per classification
    org::services::FrameTransients m_transients; // the surfaces' planes
};

} // namespace materials
