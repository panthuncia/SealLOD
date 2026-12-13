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

namespace br::assets {

void RegisterHeadlessStaticImportSettings();
void InitializeShaderArtifactCompiler();
void PrecompileShaderArtifact(const ShaderVariantRequest& request);
void PrecompileShaderBundleArtifact(const ShaderInfoBundle& shaderInfoBundle);
// Every shader bundle the renderer has compiled for D3D12 (its compile manifest, beside the shader store), resolved through
// the store again: after a shader edit, the variants only the runtime requests (terrain material evaluation, pass
// pipelines) are ready before it starts. Generated material program sources archived beside the manifest are restored to
// this process's folder first. Then the variants a setting can switch to at runtime, from a fixed list rather than the
// manifest: every deferred shading variant (each global PSO flag set, shadowing mode and dispatch variant) and CLod's deep
// visibility resolve for each flag set (docs/material/Materials_Cutover.md stage 5b).
struct RecordedShaderArtifacts {
	std::size_t resolved = 0;
	std::size_t restoredProgramSources = 0; // archived program files copied here before the replay
	std::size_t sourceNotArchived = 0;      // lines dropped: their generated source was never archived (an older build's)
	std::size_t failed = 0;                 // lines dropped: they no longer compile
	std::size_t switchableVariants = 0;     // the fixed list's variants resolved
	std::size_t switchableFailed = 0;       // of them, those that did not compile
	// "N resolved, ..." for a tool's own output, whatever its log level.
	std::string Describe() const;
};
RecordedShaderArtifacts PrecompileRecordedShaderArtifacts();

// The compiled material programs of content (docs/material/Materials_Cutover.md stage 3d3): each description goes through
// the path a content bind takes (library function, compile, generate), and each distinct program's file is written to this
// process's generated folder and to the archive beside the compile manifest, and its evaluation shader compiled. A runtime
// that then binds the same content compiles no program. A description with a normal texture is also tried with the
// reconstructed-Z decode, which the runtime switches to when the texture turns out two-channel (Material.cpp). Displacing
// programs also get their Reyes fetch variant, and the displacement dispatch over them is written and the recorded displacing
// passes compiled with it (docs/material/Materials_Cutover.md stage 4c2).
struct ContentMaterialPrograms {
	std::size_t descriptions = 0; // distinct descriptions tried, the normal-decode twins included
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
	// gets any fails (Materials_Cutover.md D18).
	std::vector<std::string> derivedFailures;
	std::string displacementDispatch;
	std::size_t displacementCases = 0;
	std::size_t displacingBundles = 0;
	// Ray hits through programmable coverage (OP6.3c): the coverage dispatch written over the class 3 programs (the set a runtime
	// starts with) and its cases, and the recorded ray tracing pipelines (CLodRtHitShader) compiled again with it.
	std::string coverageDispatch;
	std::size_t coverageCases = 0;
	std::size_t coverageRayBundles = 0;
	std::string Describe() const;
};
ContentMaterialPrograms PrecompileContentMaterialPrograms(std::span<const std::shared_ptr<const MaterialDescription>> descriptions);

// Ends a batch of the requests above: saves the shader store's index and logs one line, which this returns, giving what
// every request so far cost and why anything was not a plain hit. The store evicts when it opens (over
// SARP_SHADER_STORE_MAX_MB, default 4096: unreferenced artifacts first, then the longest unused, keeping whatever the
// last three starts used), so there is nothing to prune afterwards.
std::string FinishShaderArtifactBatch(std::string_view batch);

} // namespace br::assets
