#include <Materials/MaterialEvaluation.h>

#include <algorithm>
#include <bit>
#include <stdexcept>
#include <utility>

#include <ORGModuleServices/Modules/ModuleHost.h>
#include <ORGModuleServices/Modules/RecordHelpers.h>
#include <Materials/ClosureLighting.h>
#include <Materials/Materials.h>
#include <Materials/MaterialsModule.h>
#include <Materials/SurfaceContract.h>

#include "Render/PassExecutionContext.h"
#include "Render/PreparedPass.h"

namespace materials::evaluation {

namespace {
    constexpr std::wstring_view kClassifyShader = L"MaterialsShaders/materialClassify.hlsl";
    constexpr std::wstring_view kEvaluateShader = L"MaterialsShaders/materialEvaluate.hlsl";
    constexpr std::wstring_view kComposeShader = L"MaterialsShaders/materialOverlayCompose.hlsl";

    org::modules::ComputePipelineDesc ComposePipeline(std::wstring_view shader, std::wstring_view entry, std::string name,
        std::vector<org::modules::PipelineShaderDefine> defines) {
        auto desc = org::modules::ComputePipeline(std::wstring(shader), std::wstring(entry), std::move(name), std::move(defines));
        desc.shader.target = L"cs_6_6";
        return desc;
    }
    std::vector<org::modules::PipelineShaderDefine> FormDefines(std::span<const org::modules::PipelineShaderDefine> defines) {
        std::vector<org::modules::PipelineShaderDefine> out(defines.begin(), defines.end());
        out.push_back({ L"MATERIALS_COMPOSE_FORM", L"1" });
        return out;
    }
    // The compose stages' pipelines (ComposePipelineDescs' order): the tree pass, then the form pass.
    org::modules::ComputePipelineDesc FieldComposeDesc(std::span<const org::modules::PipelineShaderDefine> defines, std::string_view label) {
        return ComposePipeline(kComposeShader, L"ComposeFieldCS", "Materials.ComposeFieldCS" + std::string(label), { defines.begin(), defines.end() });
    }
    org::modules::ComputePipelineDesc FieldFormDesc(std::span<const org::modules::PipelineShaderDefine> defines, std::string_view label) {
        return ComposePipeline(kComposeShader, L"ComposeFormCS", "Materials.ComposeFieldFormCS" + std::string(label), FormDefines(defines));
    }

    std::wstring EntryOf(Stage stage) {
        const std::string_view name = StageName(stage);
        return std::wstring(name.begin(), name.end());
    }

    org::modules::IModulePipelineService& PipelineServiceOf(const Options& options) {
        if (!options.host) throw std::invalid_argument("materials::evaluation: no module host");
        auto* pipelines = options.host->GetService<org::modules::IModulePipelineService>();
        if (!pipelines) throw std::invalid_argument("materials::evaluation: the host offers no pipeline service");
        return *pipelines;
    }

    // The work groups of a stage's dispatch (all but Evaluate, which is indirect).
    std::array<uint32_t, 3> GroupsOf(Stage stage, const Frame& frame) {
        switch (stage) {
        case Stage::Reset: return { std::max((frame.bins + 63u) / 64u, 1u), 1u, 1u }; // thread 0 clears the record cursor
        case Stage::Commands: return { (frame.bins + 63u) / 64u, 1u, 1u };
        case Stage::Histogram:
        case Stage::PixelList: return { (frame.width + 7u) / 8u, (frame.height + 7u) / 8u, 1u };
        case Stage::BlockScan: return { BlockCount(frame.bins), 1u, 1u };
        case Stage::BlockOffsets: return { 1u, 1u, 1u };
        case Stage::Evaluate:
        case Stage::Compose:
        case Stage::ComposeForm: break;
        }
        return { 0u, 0u, 0u };
    }
} // namespace

std::string_view StageName(Stage stage) {
    switch (stage) {
    case Stage::Reset: return "ClearMaterialCountersCS";
    case Stage::Histogram: return "MaterialHistogramCS";
    case Stage::BlockScan: return "BlockScanCS";
    case Stage::BlockOffsets: return "BlockOffsetsCS";
    case Stage::PixelList: return "BuildPixelListCS";
    case Stage::Commands: return "BuildEvaluateIndirectArgsCS";
    case Stage::Evaluate: return "EvaluateMaterialGroupCS";
    case Stage::Compose: return "ComposeFieldCS";
    case Stage::ComposeForm: return "ComposeFormCS";
    }
    return {};
}

std::vector<org::modules::PipelineShaderDefine> ProgramBinDefines(std::string_view includePath, std::string_view ns) {
    const auto wide = [](std::string_view text) { return std::wstring(text.begin(), text.end()); };
    return {
        { L"MATERIALS_EVALUATE_PROGRAM", L"1" },
        { L"MATERIAL_PROGRAM_FILE", L"\"" + wide(includePath) + L"\"" },
        { L"MATERIAL_PROGRAM", wide(ns) },
        { L"MATERIALS_KERNEL_FIT", L"1" },
    };
}

org::modules::ComputePipelineDesc ProgramPipelineDesc(uint64_t key, std::vector<org::modules::PipelineShaderDefine> defines) {
    auto desc = org::modules::ComputePipeline(std::wstring(kEvaluateShader), EntryOf(Stage::Evaluate),
        "Materials.Evaluate[" + std::to_string(key) + "]", std::move(defines));
    desc.shader.target = L"cs_6_6"; // explicit, so a host's precompile of this description matches the build
    return desc;
}

std::vector<org::modules::ComputePipelineDesc> ComposePipelineDescs(std::span<const org::modules::PipelineShaderDefine> fieldDefines,
    std::string_view label) {
    if (fieldDefines.empty()) return {};
    return { FieldComposeDesc(fieldDefines, label), FieldFormDesc(fieldDefines, label) };
}

std::vector<org::modules::PipelineShaderDefine> FieldComposeDefines(std::vector<org::modules::PipelineShaderDefine> programHost,
    std::wstring_view hostFile, std::wstring_view dispatchDefine) {
    programHost.push_back({ L"MATERIALS_COMPOSE_FIELD", L"1" });
    programHost.push_back({ L"MATERIALS_COMPOSE_HOST_FILE", L"\"" + std::wstring(hostFile) + L"\"" });
    programHost.push_back({ L"MATERIALS_OVERLAY_DISPATCH", std::wstring(dispatchDefine) });
    return programHost;
}

ProgramCache::ProgramCache(org::modules::IModulePipelineService& pipelines,
    std::function<std::vector<org::modules::PipelineShaderDefine>(uint64_t key)> programDefines)
    : m_pipelines(pipelines), m_programDefines(std::move(programDefines)) {
    if (!m_programDefines) throw std::invalid_argument("materials::evaluation::ProgramCache: no program defines");
}

org::modules::ModulePipeline ProgramCache::Request(uint64_t key) {
    std::scoped_lock lock(m_mutex);
    auto& program = m_programs[key];
    // A refused request (no pipeline library yet) is asked again on the next use.
    if (!program) program = m_pipelines.RequestPipeline(ProgramPipelineDesc(key, m_programDefines(key)));
    return program;
}

std::shared_ptr<ProgramCache> SharedProgramCache(const Options& options) {
    static std::mutex mutex;
    static std::unordered_map<const void*, std::weak_ptr<ProgramCache>> caches;
    auto& pipelines = PipelineServiceOf(options);
    std::scoped_lock lock(mutex);
    auto& entry = caches[&pipelines];
    if (auto cache = entry.lock()) return cache;
    auto cache = std::make_shared<ProgramCache>(pipelines, options.programDefines);
    entry = cache;
    return cache;
}

bool PassFrame::operator==(const PassFrame& other) const {
    if (!(frame == other.frame) || steps.size() != other.steps.size()) return false;
    for (std::size_t i = 0; i < steps.size(); ++i) {
        if (steps[i].first.Identity() != other.steps[i].first.Identity()
            || steps[i].first.GetGeneration() != other.steps[i].first.GetGeneration() || steps[i].second != other.steps[i].second)
            return false;
    }
    return true;
}

Pass::Pass(Options options, Stage stage) : m_options(std::move(options)), m_stage(stage) {
    m_pipelines = &PipelineServiceOf(m_options);
    org::modules::RegisterModuleShaderRoot(*m_pipelines, kShaderPrefix, m_options.shaderDirectory, { std::string(kResourcePrefix) });
    if (!m_options.frame) throw std::invalid_argument("materials::evaluation::Pass: no frame function");
    if (m_stage == Stage::Evaluate) {
        if (!m_options.programDefines) throw std::invalid_argument("materials::evaluation::Pass: Evaluate needs program defines");
        m_programs = SharedProgramCache(m_options);
    }
}

PassBindings Pass::Declare(org::PassBuilder& builder) {
    PassBindings bindings;
    bindings.stage = m_stage;
    bindings.appendRecords = m_options.appendRecords;
    // An evaluation buffer (res::*): this pass's classification's export of it (or the host's stand-in for it), named under the
    // buffer's slot (evaluation::SlotName), which the module's shaders read. The per-bin record words are the program storage's,
    // one for every classification. Another module name (the program storage's): the host's stand-in named under the module's name.
    const bool primary = m_options.classification.empty();
    const auto exportOf = [&](std::string_view name) {
        return name == res::BinRecordWords ? std::string(name) : ClassificationExportName(m_options.classification, primary, name);
    };
    const auto hostOf = [&](const std::string& name) { return m_options.resourceName ? m_options.resourceName(name) : name; };
    const auto use = [&](std::string_view name, bool write) {
        const bool evaluationBuffer = name.starts_with("Materials::Evaluation::");
        const std::string host = hostOf(evaluationBuffer ? exportOf(name) : std::string(name));
        const auto declared = write ? builder.UnorderedAccess(std::string_view{ host }) : builder.ShaderResource(std::string_view{ host });
        if (evaluationBuffer) builder.NameUse(org::ResourceIdentifier{ SlotName(name) }, declared);
        else if (host != name) builder.NameUse(org::ResourceIdentifier{ name }, declared);
    };
    // A surface plane: this pass's classification's export (or the host's stand-in for it), named under the plane's slot, which
    // the module's shaders read (surfaceTargets.hlsli; W11). The record pool and cursor are the module's one pair.
    const auto usePlane = [&](const surface::Target& target, bool write) {
        const std::string name = surface::IsFrameTarget(target)
            ? surface::ExportName(m_options.classification, m_options.classification.empty(), target)
            : surface::ExportName({}, true, target);
        const std::string host = m_options.resourceName ? m_options.resourceName(name) : name;
        const auto declared = write ? builder.UnorderedAccess(std::string_view{ host }) : builder.ShaderResource(std::string_view{ host });
        builder.NameUse(org::ResourceIdentifier{ surface::SlotName(target) }, declared);
    };
    const surface::Target& recordCursor = surface::TargetOf(surface::plane::RecordCursor);
    const auto read = [&](std::initializer_list<std::string_view> names) { for (const auto name : names) use(name, false); };
    const auto write = [&](std::initializer_list<std::string_view> names) { for (const auto name : names) use(name, true); };
    switch (m_stage) {
    case Stage::Reset:
        write({ res::PixelCounts, res::WriteCursors });
        usePlane(recordCursor, true);
        if (m_options.compose) write({ res::ComposeCommands, res::ComposeFormCommands });
        break;
    case Stage::Histogram:
        write({ res::PixelCounts });
        break;
    case Stage::BlockScan:
        read({ res::PixelCounts, res::BinRecordWords });
        write({ res::Offsets, res::BlockSums, res::RecordBases });
        break;
    case Stage::BlockOffsets:
        // The record bases' level two, and the cursor moved past the bins' records.
        read({ res::PixelCounts, res::BlockSums });
        write({ res::Offsets, res::ScannedBlockSums, res::TotalPixelCount, res::RecordBases });
        usePlane(recordCursor, true);
        break;
    case Stage::PixelList:
        read({ res::Offsets });
        write({ res::WriteCursors, res::PixelList });
        if (m_options.compose) write({ res::ComposeCommands, res::ComposeList });
        break;
    case Stage::Commands:
        read({ res::PixelCounts, res::Offsets });
        write({ res::Commands });
        break;
    case Stage::Evaluate: {
        // A compiled program's bin addresses its records from its base (Materials_Program_Bins.md).
        read({ res::PixelList, res::BinRecordWords, res::RecordBases });
        for (const surface::Target& target : surface::Targets())
            if ((target.uses & surface::kEvaluationWrite) != 0u) usePlane(target, true);
        // The closure tables: the surface write folds a layered pixel's emission through its covers (layout 7).
        for (const std::string_view table : ClosureTableNames()) builder.ShaderResource(table);
        const std::string commands = hostOf(exportOf(res::Commands));
        bindings.commands = builder.IndirectArguments(std::string_view{ commands });
        // Each step's command count is its bin's pixel count, capped at one command (OP6.5, P1): the command processor skips an
        // empty bin's dispatch instead of launching zero groups.
        const std::string counts = hostOf(exportOf(res::PixelCounts));
        bindings.counts = builder.IndirectArguments(std::string_view{ counts });
        bindings.signature = m_pipelines->DeclareCommandSignature(
            org::modules::ConstantsDispatchCommandSignature(kCommandConstants, kCommandStride, "MaterialEvaluation"));
        break;
    }
    case Stage::Compose:
    case Stage::ComposeForm: {
        // The stored surface, read and written in place (a composed pixel's record from the pool's tail), the lists, the plan
        // table and the closure tables the fit reads. The program storage the overlay records are in is the program host's to
        // declare (its interface names it, as for Evaluate).
        for (const surface::Target& target : surface::Targets())
            if ((target.uses & surface::kEvaluationWrite) != 0u) usePlane(target, true);
        for (const std::string_view table : ClosureTableNames()) builder.ShaderResource(table);
        read({ programs::res::ComposePlans });
        write({ res::ComposeList });
        if (m_stage == Stage::Compose) write({ res::ComposeFormCommands });
        const std::string commands = hostOf(exportOf(m_stage == Stage::Compose ? res::ComposeCommands : res::ComposeFormCommands));
        bindings.commands = builder.IndirectArguments(std::string_view{ commands });
        bindings.signature = m_pipelines->DeclareCommandSignature(
            org::modules::ConstantsDispatchCommandSignature(kCommandConstants, kCommandStride, "MaterialEvaluation"));
        break;
    }
    }
    if (m_options.declare) bindings.host = m_options.declare(builder, m_stage);
    bindings.compose = m_options.compose;
    if (m_stage == Stage::Evaluate) {
        builder.PreferQueue(org::QueueKind::Compute).AutomaticQueueAssignment();
    } else if (m_stage == Stage::Compose || m_stage == Stage::ComposeForm) {
        if (m_options.fieldDefines.empty()) throw std::invalid_argument("materials::evaluation::Pass: Compose and ComposeForm need Field defines");
        builder.PreferQueue(org::QueueKind::Compute);
        bindings.pipeline = m_pipelines->DeclarePipeline(m_stage == Stage::Compose ? FieldComposeDesc(m_options.fieldDefines, m_options.label)
                                                                                   : FieldFormDesc(m_options.fieldDefines, m_options.label));
    } else {
        builder.PreferQueue(org::QueueKind::Compute);
        bindings.pipeline = m_pipelines->DeclarePipeline(org::modules::ComputePipeline(std::wstring(kClassifyShader),
            EntryOf(m_stage), "Materials." + std::string(StageName(m_stage)) + m_options.label, m_options.classifyDefines));
    }
    return bindings;
}

PassFrame Pass::MakeFrame(const org::IHostExecutionData* hostData) const {
    PassFrame made;
    if (!hostData || !m_options.frame(hostData, m_stage, made.frame)) return {};
    if (m_stage == Stage::Evaluate) {
        // The programs built so far; one still building is skipped until it lands (the revision sees it land).
        for (const auto& program : made.frame.programs) {
            auto pipeline = m_programs->Request(program.key);
            if (pipeline.Ready()) made.steps.emplace_back(std::move(pipeline), program.bin);
        }
        if (made.steps.empty()) return {};
    }
    return made;
}

// Kept recordings: Record uses its bindings and the frame Prepare makes; the run takes that frame from the frame's host data
// without side effects beyond requesting programs, and the revision names it.
void Pass::TakeFrameValues(const org::UpdateExecutionContext& execution) {
    m_taken = MakeFrame(execution.hostData);
}

void Pass::Revision(std::vector<uint64_t>& out) const {
    const auto& frame = m_taken.frame;
    out.push_back(static_cast<uint64_t>(m_stage));
    out.push_back(frame.bins);
    out.push_back(frame.width);
    out.push_back(frame.height);
    for (const auto& [index, value] : frame.constants) out.push_back((uint64_t{ index } << 32) | value);
    for (const auto& [pipeline, bin] : m_taken.steps) {
        org::modules::AppendPipelineRevision(out, pipeline);
        out.push_back(bin);
    }
}

PassFrame Pass::Prepare(const PassBindings&, const org::PassPrepareContext& preparation) const {
    return MakeFrame(preparation.preparationData);
}

Constants Pass::BuildConstants(const PassBindings& bindings, const Frame& frame,
    const std::function<uint32_t(const org::DeclaredViewToken&)>& resolve) {
    Constants constants{};
    switch (bindings.stage) {
    case Stage::Reset:
        constants[MATERIALS_CLASSIFY_BINS] = frame.bins;
        constants[MATERIALS_CLASSIFY_ARGUMENT] = bindings.appendRecords ? 1u : 0u; // keep the record cursor (Options::appendRecords)
        break;
    case Stage::BlockScan:
    case Stage::Commands: constants[MATERIALS_CLASSIFY_BINS] = frame.bins; break;
    case Stage::BlockOffsets:
        constants[MATERIALS_CLASSIFY_BINS] = frame.bins;
        constants[MATERIALS_CLASSIFY_ARGUMENT] = BlockCount(frame.bins);
        break;
    default: break;
    }
    for (const auto& constant : bindings.host.constants) {
        if (constant.index >= constants.size()) throw std::out_of_range("materials::evaluation: a host constant past the root constants");
        constants[constant.index] = constant.isView ? resolve(constant.view) : constant.value;
    }
    for (const auto& [index, value] : frame.constants) {
        if (index >= constants.size()) throw std::out_of_range("materials::evaluation: a frame constant past the root constants");
        constants[index] = value;
    }
    // The compose lists (OP7.6).
    if (bindings.compose) constants[MATERIALS_COMPOSE_FLAGS] = MATERIALS_COMPOSE_LISTS_ON;
    return constants;
}

void Pass::Record(const PassBindings& bindings, const PassFrame& passFrame, org::PassRecordContext& context) {
    const Frame& frame = passFrame.frame;
    const auto constants = BuildConstants(bindings, frame, [&](const org::DeclaredViewToken& token) { return context.Index(token); });
    if (bindings.stage == Stage::Compose || bindings.stage == Stage::ComposeForm) {
        // Indirect over the lists: Compose the field region, ComposeForm the form region.
        org::PassRecordContext::BindOptions options{};
        options.absentPrefixes = bindings.host.absentPrefixes;
        context.BindComputePipeline(bindings.pipeline.Bound(), options);
        org::modules::record::PushMiscConstants(context, constants);
        context.ExecuteIndirect(bindings.signature.Primary(), bindings.commands, 0u, 1u);
        return;
    }
    if (bindings.stage != Stage::Evaluate) {
        const auto groups = GroupsOf(bindings.stage, frame);
        org::modules::record::DispatchCompute(context, bindings.pipeline, constants, groups[0], groups[1], groups[2]);
        return;
    }
    if (passFrame.steps.empty()) return;
    org::PassRecordContext::BindOptions options{};
    options.absentPrefixes = bindings.host.absentPrefixes;
    const auto signature = bindings.signature.Primary();
    for (const auto& [pipeline, bin] : passFrame.steps) {
        context.BindComputePipeline(pipeline.Bound(), options);
        org::modules::record::PushMiscConstants(context, constants);
        context.ExecuteIndirect(signature, bindings.commands, uint64_t{ bin } * kCommandStride, 1u, bindings.counts,
            uint64_t{ bin } * sizeof(uint32_t));
    }
}

} // namespace materials::evaluation
