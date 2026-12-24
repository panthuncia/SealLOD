#pragma once

#include <BasicRenderer/Extensions/ShaderCompilationTypes.h>

#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <vector>
#include <string_view>

struct ShaderVariantRequest;
struct MaterialDescription;
struct MaterialGraphSource;
class Material;
namespace org::modules { struct ComputePipelineDesc; }
namespace org::materials::graph {
	struct MaterialGraph;
	class ProviderRegistry;
}

namespace br::assets {

void RegisterHeadlessStaticImportSettings();
void InitializeShaderArtifactCompiler();
void PrecompileShaderArtifact(const ShaderVariantRequest& request);
void PrecompileShaderBundleArtifact(const ShaderInfoBundle& shaderInfoBundle);
// Compute pipelines by the descriptions their passes declare, for a host's own modules (a contributor's pass, whose shader names its
// material program). Every one is tried; returns how many did not compile (logged by name).
std::size_t PrecompileComputePipelines(std::span<const org::modules::ComputePipelineDesc> pipelines);
// Every shader bundle the renderer has compiled for D3D12 (its compile manifest, beside the shader store), resolved through
// the store again: after a shader edit, the variants only the runtime requests (terrain material evaluation, pass
// pipelines) are ready before it starts. Generated material program sources archived beside the manifest are restored to
// this process's folder first. Then the variants a setting can switch to at runtime, from a fixed list rather than the
// manifest: every deferred shading variant (each global PSO flag set, shadowing mode and dispatch variant) and CLod's deep
// visibility resolve for each flag set (docs/material/Materials_Cutover.md stage 5b).
struct RecordedShaderArtifacts {
	std::size_t resolved = 0;
	std::size_t restoredProgramSources = 0; // archived program files copied here before the replay
	// Lines not compiled: their generated source is not here (never archived, or deleted since). They stay until the material
	// programs' preprocess, whose recompiles read them as templates (a dispatch's or a renamed program's pipelines).
	std::size_t sourceNotArchived = 0;
	std::size_t failed = 0;                 // lines dropped: they no longer compile
	std::size_t skippedPrograms = 0;        // lines not compiled: no launch is known to ask for their programs (kept)
	std::size_t switchableVariants = 0;     // the fixed list's variants resolved
	std::size_t switchableFailed = 0;       // of them, those that did not compile
	// "N resolved, ..." for a tool's own output, whatever its log level.
	std::string Describe() const;
};
RecordedShaderArtifacts PrecompileRecordedShaderArtifacts();
// Creates the large recorded compute pipelines on the GPU once, so the driver's disk cache answers the next launch instead of
// compiling for seconds each (Materials_Cutover.md D177). That cache may belong to the executable, so the program that renders must
// call this itself. Uses the renderer's device, or makes one for the call when there is none. Runs after the shaders are compiled
// and compiles none. Never throws and is no part of a run's success: without a D3D12 device, or with BR_PREPROCESS_PIPELINES=0, it
// only says so. Returns the line it logs.
std::string BuildRecordedPipelines();

// BasicRenderer's preprocess of material programs (docs/material/Materials_Overhaul_Plan.md §11.5 OP9.7; first stage 3d3 of
// Materials_Cutover.md): device-free, DXC only. The materials module's warm program cache (ORGMaterials/ProgramWarmCache.h) with this
// renderer's variants and compile function. It compiles a host's program set and writes it as the program-set archive
// (ORGMaterials/ProgramSetArchive.h) beside the compile manifest, with the shader store's artifacts:
//   - the content it is given (MaterialProgramContent: a material graph and the options it compiles with), compiled against the
//     first provider registry;
//   - known usage: the archive's programs and the usage files runtimes recorded (every program a runtime registered: a script's
//     document, an importer's content the preprocess is not given), each compiled from its archived graph against the first
//     registry that reproduces its identity, so a generator or compiler change compiles them again with no content;
//   - the terrain program in both forms and the proxy program, always.
// Each distinct program's file is written to this process's generated folder and to the archive root, and its evaluation shader
// and the variants its use needs are compiled (Reyes, voxel, ray hit, debug views, forward and coverage buckets, path tracer
// hits), then the dispatches and sets a runtime starts with. A runtime that then binds the same programs compiles none.
struct MaterialProgramContent {
	std::string name;                                     // a material it is for (diagnostics and the archive)
	std::shared_ptr<const org::materials::graph::MaterialGraph> graph; // as the bind compiles it
	// "content" (ContentProgramOptions), "content-maximal" (the same compiling the family's maximal program: a material bound on it,
	// D182) or "plain" (default options)
	std::string options = "content";
	bool hostDebug = false;                               // the host's evaluation debug dimensions (a terrain binding's)
};
// Descriptions lowered as a content bind lowers them (MaterialDescriptionGraph): each once, and one with a normal texture also
// in both decodes, reconstructed Z (0, 1, 4) and RGB (0, 1, 2): the runtime's decode follows the normal texture's format when
// the material is made (Material.cpp; two-channel formats force reconstructed Z), and a launch can see the source DXT5 where
// this process saw the processed two-channel texture, or the reverse (Materials_Cutover.md stage 5b). Gaps are counted.
struct LoweredMaterialDescriptions {
	std::vector<MaterialProgramContent> content;
	std::size_t descriptions = 0; // distinct descriptions tried, the normal-decode twins included
	std::size_t gaps = 0;         // not covered by the library function (they keep their variant at runtime too)
};
LoweredMaterialDescriptions LowerMaterialDescriptions(std::span<const std::shared_ptr<const MaterialDescription>> descriptions);
// Graph sources lowered as a content bind lowers them (BuildMaterialGraphSourceGraph): each once, and a Skyrim source (OP11.2b)
// with a normal read also in both decodes, as LowerMaterialDescriptions' twins (the bind sets the decode from the normal
// texture's real format, MaterialManager::NormalizeContentNormalChannels). Graphs that do not build are counted as gaps.
LoweredMaterialDescriptions LowerMaterialGraphSources(std::span<const std::shared_ptr<const MaterialGraphSource>> sources);
// Imported materials as a bind lowers them: each one's graph source, or the description its program is built from.
LoweredMaterialDescriptions LowerMaterials(std::span<const std::shared_ptr<Material>> materials);
// Each material of a glTF file as a bind lowers it from its glTF arguments (GlTFLoader::MaterialGraphSourcesOfFile), so a
// preprocess knows the programs of the current glTF builder. Throws when the file does not load.
LoweredMaterialDescriptions LowerGltfFileMaterials(const std::string& filePath);

struct MaterialProgramPreprocess {
	std::vector<MaterialProgramContent> content;
	// Whether `content` is everything the host's content gives. False for a run that did not look at it all (shaders only, a partial
	// model selection): it then ages and drops no archived program (ORGMaterials/ProgramSetArchive.h).
	bool completeContent = true;
	bool knownUsage = true; // the archive's programs and the runtimes' usage files
	// The registries to compile against (empty: ContentProgramProviders()). Content compiles against the first; a known program
	// against each in turn until one gives its identity (a runtime that registered fewer libraries linked fewer names).
	std::vector<std::shared_ptr<const org::materials::graph::ProviderRegistry>> providers;
};

struct ContentMaterialPrograms {
	std::size_t descriptions = 0; // distinct descriptions tried, the normal-decode twins included (LowerMaterialDescriptions)
	std::size_t content = 0;      // content graphs given
	std::size_t archived = 0;     // programs the archive held (of this build's format)
	std::size_t usage = 0;        // runtime usage files taken (unreadable ones are counted in usageUnreadable)
	std::size_t usageUnreadable = 0;
	std::size_t knownCompiled = 0;   // known programs compiled again with their identity
	std::size_t notReproduced = 0;   // known programs no registry gives the identity of (logged by name; a runtime compiles them)
	std::size_t dropped = 0;         // archived programs dropped unused (ProgramSetEntryExpired)
	std::size_t prunedFiles = 0;     // generated program files deleted: nothing names them (ProgramSourceStore::PlanPrune)
	// Known programs whose file was another generator's, and the recorded bundles that included an old file compiled again with
	// the new one (a contributor's pass).
	std::size_t renamedPrograms = 0;
	std::size_t renamedBundles = 0;
	// Recorded bundles the replay (PrecompileRecordedShaderArtifacts) skipped as nobody's, compiled here since the content gives their programs.
	std::size_t skippedBundles = 0;
	std::string archiveRejected;     // why the archive's compiled side was not this build's (its sources were still compiled)
	uint32_t generation = 0;         // the archive's generation written
	bool archiveWritten = false;
	std::size_t gaps = 0;         // not covered by the library function (they keep their variant at runtime too)
	std::size_t failed = 0;       // covered, but did not compile or generate
	std::size_t programs = 0;     // distinct programs, each compiled
	std::size_t unwritten = 0;    // programs whose file could not be written (not compiled)
	double slowestMs = 0.0;       // the slowest program's shader resolve (a compile on a store miss), wall time
	std::string slowest;          // its generated file
	// Reyes displacement (stage 4c2): displacing programs' Reyes fetch variants compiled, the displacement dispatch written (the
	// set a runtime starts with) and its cases, and the recorded displacing pass bundles compiled again with it.
	std::size_t reyesVariants = 0;
	// Two-sided programs' voxel fetch variants (stage 5b): what the runtime makes at bind for rows with voxel geometry.
	std::size_t voxelVariants = 0;
	// The proxy program's geometry variants (stage 5c; its ray hit variant counts under rayHitVariants): what every material renders through until its program is live.
	std::size_t proxyVariants = 0;
	// Every program's and the proxy's ray hit variant (stage 7): what reflection hits evaluate through.
	std::size_t rayHitVariants = 0;
	// The terrain program's debug view variants (OP7.2: MaterialBinKeys.h kMaterialProgramHostDebugViews), on both its geometries.
	std::size_t debugVariants = 0;
	// Blended programs (stage 6) and their forward AVBOIT pipelines compiled (occupancy, capture, shading per host flag set).
	std::size_t forwardPrograms = 0;
	std::size_t forwardPipelines = 0;
	std::size_t coveragePrograms = 0;  // programmable coverage's programs (OP6.3b)
	std::size_t coveragePipelines = 0; // their coverage buckets' pipelines
	// Each program's and the proxy's path tracer closest hit library compiled (stage 9).
	std::size_t pathTraceHits = 0;
	// Shaders derived from a program that generated (its evaluation shader, geometry, ray hit and proxy variants, forward
	// pipelines, path tracer closest hits) that did not compile, by name. The runtime would lack them, so a preprocess that
	// gets any fails.
	std::vector<std::string> derivedFailures;
	std::string displacementDispatch;
	std::size_t displacementCases = 0;
	std::size_t displacingBundles = 0;
	// Pipelines compiled from their passes' descriptions, recorded or not: CLod's Reyes patch rasters and the ray traced subsurface pass.
	std::size_t describedPipelines = 0;
	// Ray hits through programmable coverage (OP6.3c): the coverage dispatch written over the class 3 programs (the set a runtime
	// starts with) and its cases, and the recorded ray tracing pipelines (CLodRtHitShader) compiled again with it.
	std::string coverageDispatch;
	std::size_t coverageCases = 0;
	std::size_t coverageRayBundles = 0;
	// The terrain RVT's land-form bake: recorded page generation bundles compiled again with its defines, and how many of
	// those a run had recorded already (the same bundle, so the same key).
	std::size_t terrainBakeBundles = 0;
	std::size_t terrainBakeBundlesRecorded = 0;
	std::string Describe() const;
};
ContentMaterialPrograms PreprocessMaterialPrograms(const MaterialProgramPreprocess& request);
// The program a content graph compiles to, as PreprocessMaterialPrograms compiles it (its options against the content providers),
// on the CPU only: its identity, and its coalescing family's maximal program and function (none outside a family). All empty when
// it does not compile. For a host's report of a closed program set (Materials_Overhaul_Plan.md §11.8.3.5, OP11.3).
struct ContentProgramIdentity {
	uint64_t program = 0;
	uint64_t familyMaximal = 0;
	std::string familyFunction;
	std::string coverageClass; // the program's coverage class (org::materials::graph::CoverageClassName)
	std::string error; // why it did not compile
};
ContentProgramIdentity IdentifyContentProgram(const MaterialProgramContent& content);
// Why this process cannot read the program-set archive's programs (there is none, or it has another format); empty when it can. A
// preprocess without content checks it first: the archive is all it has.
std::string MaterialProgramArchiveProblem();
// The content programs' provider registry as registered now (the renderer's own first): a host snapshots it before and after
// registering each opt-in provider library, for MaterialProgramPreprocess::providers.
std::shared_ptr<const org::materials::graph::ProviderRegistry> ContentProgramProviderSnapshot();

// Ends a batch of the requests above: saves the shader store's index and logs one line, which this returns, giving what
// every request so far cost and why anything was not a plain hit. The store evicts when it opens (over
// SARP_SHADER_STORE_MAX_MB, default 4096: unreferenced artifacts first, then the longest unused, keeping whatever the
// last three starts used and the protected set below, which does not count towards the limit), so there is nothing to
// prune afterwards.
std::string FinishShaderArtifactBatch(std::string_view batch);

// The shader store's protected set: what the last complete preprocess, and the launches that added to it, requested. Eviction
// never takes it. Begin before the first request that must count, and commit after the last has returned, only when the run
// was complete: a run that fails, is partial or dies commits nothing, and the set stays as it was. A refusal is logged as a
// warning and is no failure of the run: its shaders are in the store, only not protected.
enum class ProtectedShaderArtifacts {
	Replace, // the run requested everything a launch needs: what only the old set had is evictable again
	Add,     // the run knows of a part: nothing leaves the set
};
struct ProtectedShaderArtifactsReport {
	bool ok = false;
	std::string line; // what was logged
};
ProtectedShaderArtifactsReport BeginProtectedShaderArtifacts(std::string_view run);
ProtectedShaderArtifactsReport CommitProtectedShaderArtifacts(std::string_view run, ProtectedShaderArtifacts mode);

} // namespace br::assets
