#pragma once
// Material classification and evaluation (docs/material/Materials_Module_Plan.md stage 8 in BasicRenderer): the passes that
// sort the visibility buffer's pixels by material bin and evaluate each bin's pixels with its program into the surface
// (SurfaceContract.h's kEvaluationWrite targets). Shaders: MaterialsShaders/materialClassify.hlsl and materialEvaluate.hlsl.
//
// The module owns the passes' order of work, their pipelines (through the host's IModulePipelineService), the classification
// buffers' names and layouts, the command layout and the surface write. The host owns what a pixel is and what a bin means:
//   - in HLSL, MaterialsHost/materials_classify.hlsli (a pixel's bin) and the program host (materialProgram.hlsli's
//     interface: a pixel's sample and instance), with materials_surface.hlsli (the surface targets);
//   - in C++, Options: the resources its half reads and the constants it binds (declare), and per frame the bins, the
//     programs and its frame constants (frame). A bin is one of the host's material variants in use; a program is the
//     evaluation shader compiled with the host's defines for a variant key (programDefines).
// The host creates the classification buffers (sized by its bin capacity and render resolution) and registers them under
// res::*; the passes declare them.
#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <Materials/Materials.h>
#include <Materials/RootConstants/materialClassifyRootConstants.h>
#include <Materials/RootConstants/materialOverlayRootConstants.h>
#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include <ORGModuleServices/Modules/ModuleRootAbi.h>

#include "Render/PassBuilders.h"
#include "RenderPasses/Base/TypedRenderGraphPass.h"

namespace org { struct IHostExecutionData; }
namespace org::modules { class IModuleHost; }

namespace materials::evaluation {

// The buffers: res::* (Materials.h).

inline constexpr uint32_t kBlockSize = 1024;     // counts a scan block holds (MATERIAL_SCAN_BLOCK)
inline constexpr uint32_t kMaxBins = kBlockSize * kBlockSize; // what the two-level scan reaches
inline constexpr uint32_t kPixelRefStride = 12;  // PixelRef: pixel, visibility key
inline constexpr uint32_t kCommandConstants = 4; // the root constants a command writes
inline constexpr uint32_t kCommandStride = 28;   // MaterialEvaluationIndirectArgs: 4 constants, 3 dispatch arguments
inline constexpr uint32_t kExecutionGroupSize = 64;
inline constexpr uint32_t kComposeLists = 2;     // the compose list's regions: field, form (include/composeList.hlsli)

inline constexpr uint32_t BlockCount(uint32_t bins) { return (bins + kBlockSize - 1u) / kBlockSize; }

// The passes, in the order they run.
enum class Stage : uint32_t {
    Reset,        // clears the counts and cursors
    Histogram,    // counts each bin's pixels
    BlockScan,    // scan level one
    BlockOffsets, // scan level two: the bins' offsets and the total
    PixelList,    // lists each pixel under its bin
    Commands,     // one evaluation command per bin
    Evaluate,     // evaluates each active bin's pixels into the surface
    Compose,      // composes the overlay sources over the listed pixels' stored surface, in registers (OP7.6; built with sources)
    ComposeForm,  // the pixels Compose could not hold in registers, composed with the plans (OP7.6; built with Compose)
};
std::string_view StageName(Stage stage); // the entry point's

using Constants = std::array<uint32_t, org::modules::abi::NumMiscUintRootConstants>;

// A root constant the host's half reads (Histogram, PixelList, Evaluate): a declared view's descriptor index, resolved when
// the pass records, or a value fixed for the declaration.
struct HostConstant {
    uint32_t index = 0;
    org::DeclaredViewToken view{};
    uint32_t value = 0;
    bool isView = false;
};
inline HostConstant ViewConstant(uint32_t index, org::DeclaredViewToken view) { return {index, view, 0u, true}; }
inline HostConstant ValueConstant(uint32_t index, uint32_t value) { return {index, {}, value, false}; }

// What the host's declare returns.
struct HostBindings {
    std::vector<HostConstant> constants;
    // Evaluate: name prefixes of slots its programs may name that this declaration binds as absent (a feature the host has
    // off). Static storage.
    std::span<const std::string_view> absentPrefixes;
};

// An evaluation step: a program (the host's variant key) over its bin's command.
struct Program {
    uint64_t key = 0;
    uint32_t bin = 0;
    bool operator==(const Program&) const = default;
};

// The compose (materialOverlayCompose.hlsl; Materials_Blend_Approach_Study.md R1-R3): after evaluation, over the compose
// lists (include/composeList.hlsli: the pixels the classification lists for the host's Field sources, Materials/OverlaySources.h),
// each pixel takes its object's source weight, and only where it is above 0 decodes its stored surface, evaluates the source's
// surface and composes it (MixOver or LayerOver, the endpoints exact) in registers within the high budget (Stage::Compose), else
// (Stage::ComposeForm) refitted with the plan for its stored shape and the source from the plan table (Materials/ComposePlans.h;
// a shape with none is left as it is), and stores it again with a record from the pool's tail. Ray consumers and the path tracer
// never see the composition (the owner's answer 5: raster only).
// A stage's work for one frame, from the host's frame.
struct Frame {
    uint32_t bins = 0;                 // the bins in use: Reset, BlockScan, BlockOffsets, Commands
    uint32_t width = 0, height = 0;    // the visibility buffer: Histogram, PixelList
    std::vector<Program> programs;     // Evaluate, in the host's order
    // The host's per-frame root constants (index, value): its frame values the pixel resolve reads.
    std::vector<std::pair<uint32_t, uint32_t>> constants;
    bool operator==(const Frame&) const = default;
};

struct Options {
    // Required. The host's module services: the passes declare and request their pipelines through its IModulePipelineService.
    org::modules::IModuleHost* host = nullptr;
    // The folder the host staged the module's shaders in, registered as the module's shader root (kShaderPrefix). Empty: the
    // host registered it.
    std::filesystem::path shaderDirectory;
    // Optional. The host's resources for a stage (its visibility and geometry inputs, its frame constants buffer, the surface
    // targets' other users' needs) and the root constants they bind. The module declares its own buffers and, for Evaluate,
    // the surface targets.
    std::function<HostBindings(org::PassBuilder&, Stage)> declare;
    // Required. A stage's frame for the frame's host data (null host data: none). False: the stage does nothing this frame.
    std::function<bool(const org::IHostExecutionData*, Stage, Frame&)> frame;
    // Required for Evaluate: the defines of program `key`, with the host's own (its geometry fetch's) configuration.
    std::function<std::vector<org::modules::PipelineShaderDefine>(uint64_t key)> programDefines;

    // A second classification, over another set of samples than the visibility buffer (ray hits, say), uses these. Empty and
    // false: the primary classification.
    //   - classification: the classification instance whose surface the passes write (ModuleOptions::classifications' name, as
    //     the module's exports name it). Empty: the primary. Each pass declares that classification's surface export for every
    //     plane it uses and names it under the plane's slot (surface::SlotName), which the module's shaders read, and so for
    //     each classification buffer it uses (its export, ClassificationExportName, under evaluation::SlotName); the record
    //     pool and cursor and the per-bin record words are the module's one set (the primary's names).
    //   - resourceName: the name of the host's resource that stands in for a module name (the classification's buffer and
    //     surface exports, the record pool and cursor, the program storage). The pass declares it, named under the slot (or,
    //     for the program storage, under the module's name), so the shaders read it. Return the name itself to use the
    //     module's resource.
    std::string classification;
    //   - classifyDefines: defines for the classification stages' pipelines, which select the host's classification.
    //   - label: appended to the pipelines' names.
    //   - appendRecords: Reset leaves the record cursor alone, so this classification's records follow the ones already in
    //     the pool this frame. Its host shares the pool and cursor, and runs after the primary evaluation.
    std::function<std::string(std::string_view)> resourceName;
    std::vector<org::modules::PipelineShaderDefine> classifyDefines;
    std::string label;
    bool appendRecords = false;

    // The compose lists (OP7.6; include/composeList.hlsli): Reset clears their commands, PixelList lists the pixels the host's
    // classification marks (MATERIALS_HOST_CLASSIFY_COMPOSE). A host that builds Compose (it has Field sources) sets it.
    bool compose = false;
    // Compose and ComposeForm: the defines of the Field pipelines (FieldComposeDefines with the host's program host and overlay
    // dispatch). Required with Compose.
    std::vector<org::modules::PipelineShaderDefine> fieldDefines;
};

// A compiled program's bin (docs/material/Materials_Program_Bins.md): the defines materialEvaluate.hlsl evaluates the program
// with (MATERIALS_EVALUATE_PROGRAM, MATERIAL_PROGRAM_FILE, MATERIAL_PROGRAM, MATERIALS_KERNEL_FIT), from its generated file's
// include path ("MaterialsPrograms/p_<key>.hlsli", under the host's registered program root) and namespace ("mp_<key>"). A host's
// programDefines returns these, with its own, for the bin's key. The bin's record words are the program's high-preset record
// (slab::mg::Program::fits[0].recordBytes / 4), which the host writes to res::BinRecordWords at the bin.
std::vector<org::modules::PipelineShaderDefine> ProgramBinDefines(std::string_view includePath, std::string_view ns);

// The pipeline of an evaluation program: materialEvaluate.hlsl with the host's defines for `key`. Hosts precompile it from this.
org::modules::ComputePipelineDesc ProgramPipelineDesc(uint64_t key, std::vector<org::modules::PipelineShaderDefine> defines);
// The compose stages' pipelines, Compose's and ComposeForm's, with `fieldDefines` (Options::fieldDefines; empty: none). Hosts
// precompile them from these.
std::vector<org::modules::ComputePipelineDesc> ComposePipelineDescs(std::span<const org::modules::PipelineShaderDefine> fieldDefines,
    std::string_view label = {});
// The Field pipelines' defines (MATERIALS_COMPOSE_FIELD) from the host's: its program host's (MATERIALS_PROGRAM_HOST_FILE and
// its other interface defines), its compose hook file (MATERIALS_COMPOSE_HOST_FILE, an include path) and its overlay dispatch's
// include path (MATERIALS_OVERLAY_DISPATCH, ProgramSourceStore::WriteOverlayDispatch's defineValue).
std::vector<org::modules::PipelineShaderDefine> FieldComposeDefines(std::vector<org::modules::PipelineShaderDefine> programHost,
    std::wstring_view hostFile, std::wstring_view dispatchDefine);

// The evaluation programs of a host: requested on first use (built asynchronously; RequestProgram's handle is not Ready until
// built), kept while the cache lives. Thread-safe. One per host; the Evaluate pass and the host's variant warm-up share it.
class ProgramCache {
public:
    ProgramCache(org::modules::IModulePipelineService& pipelines,
        std::function<std::vector<org::modules::PipelineShaderDefine>(uint64_t key)> programDefines);
    org::modules::ModulePipeline Request(uint64_t key);

private:
    org::modules::IModulePipelineService& m_pipelines;
    std::function<std::vector<org::modules::PipelineShaderDefine>(uint64_t key)> m_programDefines;
    std::mutex m_mutex;
    std::unordered_map<uint64_t, org::modules::ModulePipeline> m_programs;
};

// The program cache Options' host and programDefines make, shared by every pass made with that host. Created on first use.
std::shared_ptr<ProgramCache> SharedProgramCache(const Options& options);

struct PassBindings {
    Stage stage = Stage::Reset;
    org::modules::ModulePipeline pipeline; // all stages but Evaluate
    org::modules::ModuleCommandSignature signature; // Evaluate, Compose, ComposeForm
    org::ResourceBindingToken commands{}; // Evaluate, Compose, ComposeForm: the commands as indirect arguments
    org::ResourceBindingToken counts{};   // Evaluate: the per-bin pixel counts, each step's command count (0 skips an empty bin)
    HostBindings host;
    bool appendRecords = false; // Reset: Options::appendRecords
    bool compose = false; // Options::compose (the stages that touch the lists): MATERIALS_COMPOSE_FLAGS
};

// What a stage records: the frame, and for Evaluate its programs' pipelines (those built).
struct PassFrame {
    Frame frame;
    std::vector<std::pair<org::modules::ModulePipeline, uint32_t>> steps; // Evaluate: (program, bin)
    bool operator==(const PassFrame& other) const;
};

// One stage. The host builds the six (with overlay sources: Compose and ComposeForm too) in Stage order (RenderGraph::BuildPass<Pass>(name, options, stage)) where its frame
// has the visibility buffer and before its readers of the surface. Every stage prefers the compute queue.
class Pass final : public org::TypedRenderGraphPass<Pass, PassFrame, PassBindings> {
public:
    Pass(Options options, Stage stage);

    PassBindings Declare(org::PassBuilder& builder);
    void TakeFrameValues(const org::UpdateExecutionContext& execution) override;
    void Revision(std::vector<uint64_t>& out) const;
    PassFrame Prepare(const PassBindings& bindings, const org::PassPrepareContext& preparation) const;
    static void Record(const PassBindings& bindings, const PassFrame& frame, org::PassRecordContext& context);

    // The constants a stage records (the module's, the host's declared ones, then its frame's). Exposed for tests.
    static Constants BuildConstants(const PassBindings& bindings, const Frame& frame,
        const std::function<uint32_t(const org::DeclaredViewToken&)>& resolve);

private:
    PassFrame MakeFrame(const org::IHostExecutionData* hostData) const;

    Options m_options;
    Stage m_stage;
    org::modules::IModulePipelineService* m_pipelines = nullptr;
    std::shared_ptr<ProgramCache> m_programs;
    PassFrame m_taken;
};

} // namespace materials::evaluation
