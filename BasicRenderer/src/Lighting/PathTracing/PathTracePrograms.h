#pragma once
// Material programs in the path tracer (OP5 stage 9; docs/material/Materials_Cutover.md). Each program of the program table
// (Integrations/Materials/Programs/BrMaterialPrograms.h, BrMaterialPathTraceProgramSet) gets a radiance hit group of its own,
// whose closest hit is pathTrace.lib.hlsl compiled with PATH_TRACE_PROGRAM and the program's defines. Ray generation selects it
// per hit (PathTraceProgramGroup: HitObject::SetShaderTableIndex), and the selection reads this tracker's group table:
//
//   word 0      the proxy program's hit group record, or 0
//   word 1 + p  program p's hit group record (p its index in the program table), or 0 for none
//
// A program's closest hit compiles on a shader worker once the program appears in the table, against the path tracer's own
// library (its descriptor slots: ShaderLibraryInfo::fixedSlots), and joins the state object once compiled. The state object is
// rebuilt in the background when the compiled set changes; until the new one exists, the last table stays bound, and rows whose
// program has no hit group in it shade through the proxy's (or the fixed closest hit, without a proxy instance). Nothing
// compiles synchronously, and a warm launch finds every closest hit in the shader store: the preprocess compiles them
// (PrecompilePathTraceProgramLibraries).

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <BasicRenderer/Extensions/Resources/DynamicStructuredBuffer.h>
#include <ORGModuleServices/Modules/ModulePipelineService.h>

#include "Pipeline/PipelineState/PSOManager.h"

namespace org {
	class RenderPassBuilder;
	using PassBuilder = RenderPassBuilder;
}

namespace br::render {

	// The library of a program's closest hit, from its bin's defines (BrMaterialProgramDefines), and its hit group's name. Empty
	// path when the defines name no program. D136 (pathTrace.lib.hlsl): transmits says the program's surface can transmit
	// (org::materials::graph::GeneratedProgram::transmits), so its closest hit compiles the transmission lobe and the interior events
	// (PATH_TRACE_PROGRAM_TRANSMITS) in a scene that does (sceneTransmits: the main library's PATH_TRACE_SCENE_TRANSMITS). The proxy
	// stands in for any program, so it compiles them whenever the scene does.
	struct PathTraceProgramLibrary {
		RayTracingPipelineRecipe::Library library;
		std::string hitGroup;
	};
	PathTraceProgramLibrary MakePathTraceProgramLibrary(const std::vector<org::modules::PipelineShaderDefine>& binDefines, bool proxy, bool transmits,
		bool sceneTransmits);

	// Whether the pixel watch is on (pathTracingWatch.hlsli; ORGCLOD_RT_PIXEL_WATCH=<luminance> above 0, read once). The path tracer's
	// main library and every program's closest hit then compile with PATH_TRACE_WATCH=1; without it the watch is not in the
	// code at all (a program closest hit's watch, PathTraceWatchProgramHit, was about an eighth of its DXC work: CT2). A debug
	// session with the watch on compiles its closest hits on demand unless the preprocess ran with it too.
	bool PathTraceWatchRequested();

	// The path tracer's main library's scene define (pathTrace.lib.hlsl PATH_TRACE_SCENE_TRANSMITS; D136): whether any program of the
	// published set but the proxy transmits. Ray generation compiles the interiors, the random walk and dispersion only then. MakePathTraceState's defines are followed by it, then by the lens's; the preprocess compiles every
	// main library for both values. PathTraceSceneTransmitsIn reads it from a library's defines (true when absent).
	inline constexpr const wchar_t* kPathTraceSceneTransmitsDefine = L"PATH_TRACE_SCENE_TRANSMITS";
	bool PathTraceSceneTransmits();
	// How path traced subsurface shades (the setting pathTracingSubsurfaceMode): the hybrid estimator (OP10.7, the default), its
	// local fallback (OP10.6, pathTrace.lib.hlsl PATH_TRACE_FLAG_SUBSURFACE_FALLBACK), or the full random walk, the reference (OP10.7,
	// PATH_TRACE_FLAG_SUBSURFACE_WALK). Its default comes from BR_PT_SUBSURFACE_FALLBACK=1, else BR_PT_SUBSURFACE_WALK=1.
	inline constexpr const char* kPathTracingSubsurfaceModeSetting = "pathTracingSubsurfaceMode";
	inline constexpr uint32_t kPathTraceSubsurfaceHybrid = 0u;
	inline constexpr uint32_t kPathTraceSubsurfaceFallback = 1u;
	inline constexpr uint32_t kPathTraceSubsurfaceWalk = 2u;
	bool PathTraceSceneTransmitsIn(const std::vector<std::pair<std::wstring, std::wstring>>& defines);

	// The preprocess: each program's closest hit compiled against the path tracer's library, as the runtime asks for it: for each
	// union (a provider-resource union's programs, D138), the default library, then the library with each of mainDefineSets (the
	// polynomial lenses' defines, LensManager::PolynomialShaderDefineSets), each library's defines after the union's `leading` (the
	// ray hit defines, CLodRtHitDefines: the coverage dispatch, OP6.3c2, then its provider resource slots), as MakePathTraceState
	// puts them first. Every union's closest hits compile in one parallel loop, so no union waits for another's slowest. Returns
	// the libraries that compiled and the hit groups that did not (each also logged as an error): a closest hit that does not
	// compile leaves its program without a hit group at runtime, so the preprocess fails on any.
	struct PathTracePrecompile {
		size_t compiled = 0;
		std::vector<std::string> failed;
	};
	struct PathTraceProgramUnion {
		std::vector<std::vector<org::modules::PipelineShaderDefine>> binDefines;
		std::vector<bool> proxy;
		std::vector<bool> transmits;
		// Each program's estimated compile cost (its generated file's bytes; empty: equal): the closest hits compile longest
		// first, so the loop does not end on one long compile started late (CT2).
		std::vector<uint64_t> cost;
		std::vector<std::pair<std::wstring, std::wstring>> leading;
	};
	PathTracePrecompile PrecompilePathTraceProgramLibraries(const std::vector<PathTraceProgramUnion>& unions,
		const std::vector<std::vector<std::pair<std::wstring, std::wstring>>>& mainDefineSets = {});

	// The closest hits a path tracer asked for (PathTracePrograms::Select) that still compile. Until they are in, the rows of their
	// programs shade through the proxy's hit group.
	uint32_t PathTraceProgramsCompiling();

	class PathTracePrograms {
	public:
		PathTracePrograms();

		// The base recipe with every program whose closest hit has compiled against base's library, sorted by program index,
		// their hit groups after base's (the first at record firstGroup), and the group table for that state object. key is 0
		// without programs; library identifies base's library. Starts compiles of new programs' closest hits on shader workers.
		struct Selection {
			RayTracingPipelineRecipe recipe;
			std::vector<uint32_t> groupWords;
			uint32_t programs = 0;
			uint64_t key = 0;
			uint64_t library = 0;
			// The published set has the proxy program and its closest hit still compiles: the path tracer waits for it, so no
			// bound row's hit ends in the unbound hit (Materials_Cutover.md stages 14b, 14c).
			bool awaitingProxy = false;
		};
		Selection Select(const RayTracingPipelineRecipe& base, uint32_t firstGroup);
		// Changes when the published programs or the compiled closest hits do.
		uint64_t Revision() const;

		// The group table the bound state object's selection reads.
		const std::shared_ptr<DynamicStructuredBuffer<uint32_t>>& Groups() const { return m_groups; }
		void UploadGroups(const std::vector<uint32_t>& words);

		// What ray generation and a program's closest hit read beside the path tracer's own resources: the program table's
		// bindings, instances, constants, spans, dynamic and per-instance records and proxy rows, and the footprint feedback.
		static void Declare(org::PassBuilder& builder);

	private:
		struct Shared;
		std::shared_ptr<Shared> m_shared;
		std::shared_ptr<DynamicStructuredBuffer<uint32_t>> m_groups;
		uint32_t m_groupCapacity = 0;
	};

} // namespace br::render
