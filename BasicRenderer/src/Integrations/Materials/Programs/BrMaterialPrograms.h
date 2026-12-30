#pragma once
// Compiled material programs in BasicRenderer (docs/material/Materials_Program_Bins.md): the program table, the bins keyed by
// compiled program, and the content-sized record pool.
//
// A program bin is a slot of the MaterialManager's bin registry (MaterialBinRegistry) under a program key, kMaterialProgramBinFlag with
// the program's index in this table in the low bits. It is published with the other slots (PublishedMaterialState), so the
// module's classification sizes, scans and lists it, and the Evaluate pass runs it with the program's defines
// (BrMaterialProgramDefines: org::materials::evaluation::ProgramBinDefines). Pixels reach the bin through a binding: a material table
// row bound to a program instance is listed under the program's bin (shaders/host/materials/materials_classify.hlsli).
//
// A binding goes live only when its program's pipeline is built and its bin is published. Until then the row renders through the
// proxy program (stage 5c; docs/material/Materials_Cutover.md): one built-in program, compiled at startup and warmed by the
// preprocess, that writes a constant surface from a small instance per material (BrMaterialProxyProgram,
// MakeBrMaterialProxyInstance). Every number is instance data, so all materials share it. A row whose proxy is not built yet, or
// that has no proxy instance, renders as it did (its own variant's bin). A row already live on another program keeps that one.
//
// The buffers below are families of the renderer's module publication service (OP6b.2; docs/material/Module_Resource_Ownership.md
// §8 and §9). The materials module owns and exports the program storage, the record words, the record pool, its cursor and the
// footprints (ORGMaterials/MaterialsModule.h, ProgramBuffer); the table fills them through the module. The table's own are the row
// records and the bucket flags, which join the module's program storage group (RegisterProgramHostFamily), so a frame binds the
// row records and the storage they name instance rows of from one post, and the old-path counters:
//   Builtin::MaterialPrograms::RowRecords  BrMaterialRowRecord per material table row (shaders/host/materials/
//                                   materials_row_record.hlsli), the fields below:
//     binding        uint4: (instance row + 1, bin, Reyes bin, voxel bin); 0 = not bound, ~0 = the program has no bin for that
//                    geometry yet
//     proxyRow       its proxy instance row + 1, or 0 (stage 9, below)
//     rayHitBin      the bin its reflection ray hits list under while the row is live on a program whose ray hit variant is
//                    built (stage 7, below); ~0: the fixed hit shade
//     displacement   uint4: (displacement case, instance row, UV set, bound) while the row's Reyes patches displace through its
//                    program (stage 4c2, below): the UV set its displacement slice reads and the program's bound over the
//                    instance's values (asfloat; ProgramRuntime::DisplacementBound), so the dicing reads no material row (OP6.4);
//                    (0, 0, 0, 0): the fixed row displaces (terrain) or nothing does
//     forwardBuckets uint2: its program's raster buckets + 1 for unskinned and skinned geometry, while the row is live on a
//                    blended program with that forward bucket live (stages 6 and 6c, below) or on a programmable coverage's
//                    program with that coverage bucket live (OP6.3b, below); 0: the row's own
//     coverage       uint2: (coverage case, raster sample bits) while the row is bound to a programmable coverage (OP6.3c,
//                    below); (0, 0): the row's coverage row
//     compose        1 while an object drawing the row opted into a Field source (SetInstanceOverlay; OP7.6): the classification
//                    lists the row's pixels for the compose pass (materials_classify.hlsli); 0: not listed
//   Builtin::MaterialPrograms::MeshStreams  uint words: per mesh template row, the named attribute sets programs read as
//                                   geometry streams (BrMeshStreams.h; OP8.3)
//   Builtin::MaterialPrograms::BucketFlags  uint per published raster bucket: its MaterialRasterFlags (the remap's skinned key)
// The module's:
//   Materials::Programs::Rows       MaterialsInstanceRow per instance
//   Materials::Programs::Constants  the constant pool, 16 bytes a row
//   Materials::Programs::Spans      MaterialBindingSpanEntry per binding role of an instance
//   Materials::Programs::DynamicOffsets  two uints per instance (this post's record and the last's): the first row of its per-frame dynamic record in Dynamic, or ~0
//   Materials::Programs::Dynamic    the per-frame dynamic records (ORGMaterials/MaterialDynamicRecord.h: presence mask, then the
//                                   data in the program's per-frame layout), from SetDynamicValue (stage 3d), and the
//                                   per-instance records (in the program's per-instance layout), from SetInstanceValue (3d2)
//   Materials::Programs::InstanceRecords  the per-instance records' table by (object id, program) (MaterialDynamicRecord.h)
//   Materials::Programs::Footprints  the footprint feedback words (MaterialsShaders/include/materialFootprint.hlsli): per instance
//                                   row, the finest log2 footprint of each coordinate base its program reports (stage 3e)
//   Materials::Evaluation::BinRecordWords  per bin (sized with the registry's slots), in the group
//   the record pool and its cursor  (Builtin::Surface::RecordPool, RecordCursor): the pool GPU-written, a new version when it
//                                   grows to the words frames ask for (the cursor read back after the graph), never shrinking; the
//                                   cursor GPU-modified, starting at zero (the classification resets and advances it)
//   (Footprints, above, are GPU-modified: a growth is a new version of empty words; each readback's submission resets the
//   words in place, after its copy, so a reset changes no binding.)
//
// Host geometry variants (stage 3f): a program is compiled once per geometry representation BasicRenderer's CLod draws it on.
// Each variant is the host's fetch code for that representation with the same program: triangles (the plain bin), Reyes patches
// (PSO_CLOD_REYES_PATCH) and voxels (PSO_CLOD_VOXEL), each in a bin of its own (the program's key with
// kMaterialProgramReyesPatchGeometry or kMaterialProgramVoxelGeometry). Representations are the host's concept: the program, its
// library and its generated source never see them; the host supplies each input the program requires, or reports it missing
// through the sample interface (materials_program_host.hlsli). The Reyes and voxel variants are made when a program is bound
// (stage 5b; docs/material/Materials_Cutover.md, owner decision "Geometry variants compile upfront"): a displacing program's
// Reyes variant, and the voxel variant of a program bound to a material row whose CLod geometry has voxels (the mesh manager
// notes those rows when it registers a template: NoteBrMaterialVoxelGeometryRows). The variant's bin is acquired and its
// pipeline requested in the background; once built and published, every binding into the program names it. Until then such
// pixels keep their fixed-path variant's bin. The preprocess compiles the voxel variant of every two-sided program (CLod forks
// voxels for double-sided parts), so a warm launch finds them in the shader store.
//
// Reyes displacement (stage 4c2; docs/material/Materials_Cutover.md): a program with a displacement output is a displacement case,
// and the module's program sources (ORGMaterials/ProgramSourceStore.h, one store per process here) keep the displacement dispatch over
// every case this process has bound, which the host's displacing passes compile with (MATERIALS_DISPLACEMENT_DISPATCH;
// clodProgramDisplacement.hlsli). The set starts from the one the last preprocess wrote (the program-set archive), so a
// warm launch starts with the dispatch the preprocess compiled.
// The passes build a new dispatch in the background and report which one they run (SetBrMaterialDisplacementDispatchActive);
// the table marks a row's displacement live (the row records' displacement) only while the active dispatch has its case and
// the program's Reyes variant is live, so the dicing and the program's Reyes fetch switch together. A displacing program's
// Reyes variant is made when it is first bound, not on demand. Until a row's displacement is live it is not displaced: Reyes
// displaces content only through programs (stage 14b; terrain by its own heights).
//
// Coalescing (stage 5d; docs/material/Materials_Fit.md §9): every 8 commits the table reads the per-bin pixel counts back
// (Materials::Evaluation::PixelCounts) and gives the runtime each program's pixels (its bin's and its geometry variants'). The
// runtime (ProgramRuntime::Coalesce) decides: a live content program of a coalescing family whose pixels were 1 to 8,191 at two
// readbacks in a row (BR_MATERIAL_COALESCE_PIXELS; 0 turns coalescing off) runs on its smallest live superset in the family:
// fewest extra optional inputs, then the lowest hash, neither displacing, and here its geometry variants live where the child's
// are. The table moves the child's live rows: each gets an instance of the parent from its target instance's family data
// (ProgramRuntime::AddFamilyInstance; the neutral values in the absent inputs), so the child's bin runs empty. The child keeps its instances and its bin; the coalescing stays until the
// row rebinds (a coalesced bin's pixels are not counted apart). A program that is a parent does not coalesce, and a coalesced one
// is no parent. A row waiting for its program also renders through such a parent, before the constant proxy.
//
// Forward/AVBOIT (stages 6 and 6c; docs/material/Materials_Cutover.md C6): a blended program (alpha mode blend, no displacement)
// gets raster buckets of its own, keyed by its slot (program index + 1) in the raster flags' program bits and by geometry: one
// without and one with MaterialRasterFlagsSkinned (BrMaterialProgramForwardFlags), two-sided when the program is. The table
// acquires the unskinned bucket at the program's first commit and the skinned one once a published bucket is skinned, through
// the MaterialManager's raster buckets, and releases both when the program retires. A bucket's AVBOIT pipelines run the
// program's kernel in the pixel shader (BrMaterialProgramForwardDefines; include/materials/clodHostProgramSurface.hlsli) on the
// triangle CLod fetches for the fragment; every other pass draws it with its geometry flags' pipelines
// (CLodRasterBucketTraitShadingVariant). Once a bucket is published and its occupancy, capture and shading pipelines are built
// (shading for the frame's host flags: SetBrMaterialForwardShadingFlags), each row live on the program has its clusters of that
// geometry moved into the bucket (the row records' forwardBuckets, read by clodHostMaterial.hlsli's ClodHostRasterBucket).
// Until then, and for rows on the proxy, the row's clusters keep their own bucket and the fixed resolve.
//
// Programmable coverage (class 3; Materials_Overhaul_Plan.md OP6.3b): a masked program whose coverage is programmable and that
// does not displace gets raster buckets of its own the same way, keyed by MaterialRasterFlagsCoverageProgram, alpha test and its
// slot (BrMaterialProgramCoverageFlags). Their pipelines, every raster's (visibility, single view and not, the virtual shadow
// map's, and both software rasters), run the program's coverage slice in the coverage hooks (BrMaterialProgramCoverageDefines;
// include/materials/clodHostRasterMaterial.hlsli), with the raster sample asking for what the slice reads
// (BrCoverageRasterSampleRequirements). All are requested at the program's first commit; once all are built and the bucket is
// published, each row live on the program moves into it (the row records' forwardBuckets). Until then the row draws in its own
// bucket and tests its row (the description's coverage).
//
// Program raster keys (OP6.5; docs/material/Materials_Cutover.md stage 10, W21): a row whose program's alpha test and
// two-sidedness give other raster flags than its material's technique (MaterialManager::UpdateRowRasterKeys) names that key
// (SetRowRasterKeys). The table holds a bucket per key and geometry key with plain flags (BrMaterialProgramKeyFlags, no program
// slot: the bucket materials with those flags draw in) and requests every raster's pipeline; once built and published, the
// row's clusters draw in it (the row records' forwardBuckets), live or pending. Blended, displacing and class 3 programs name
// no key: they have buckets of their own.
//
// Ray-traced reflections (stage 7; docs/material/Materials_Cutover.md): the table requests every program's ray hit variant
// (kMaterialProgramRayHitGeometry, PSO_CLOD_RAY_HIT) at its first commit. The preprocess compiles it for every program and the
// proxy. Once built, each row live on the program lists its hits under the program's bin in the hit classification
// (the row records' rayHitBin, read by materials_classify.hlsli under MATERIALS_HOST_RAY_HITS). The variant evaluates the
// kernel at the hit with ray-cone derivatives and stores layout 7 in the hit surface (Integrations/Materials/Evaluation
// BrMaterialEvaluation.h). Other hits keep the fixed hit shade.
//
// Path tracer (stage 9; docs/material/Materials_Cutover.md): the path tracer gives each program a hit group of its own
// (Lighting/PathTracing/PathTracePrograms.h). The table publishes its programs for it (BrMaterialPathTraceProgramSet). A row
// keeps its proxy instance after its binding goes live (the row records' proxyRow): the path tracer shades the row through
// the proxy's hit group while its own program has no hit group in the state object yet.
//
// Texture streaming (stage 3e) is a client of the footprint feedback: every 8 commits the table reads the footprints back for the
// module (ORGMaterials/ProgramFeedback.h, FootprintFeedback), which turns each (instance row, base) into its textures' footprints
// with the program's feedback plan, and resets them. The footprint sink (MaterialManager:
// TextureStreamingManager::ReportTextureFootprints) receives them as (streaming texture id, footprint).
//
// The module's program runtime (::org::materials::ProgramRuntime; Materials_Overhaul_Plan.md §11.1, OP6b.2) holds the programs by
// content key, their instance rows and reference counts, retirement, the dynamic and per-instance values, the program files
// (through the process's ProgramSourceStore), coalescing, the footprint feedback and the record pool's growth (OP6b.2c); the
// table keeps what depends on material rows, geometry variants and consumers' pipelines, indexed by the runtime's program index,
// reads the module's buffers back and uploads them.
//
// Publication (OP6b.2b, OP6b.3c): the runtime's storage (rows, constant blocks, spans, value records), the record words and the
// row records, which name instance rows, are one group of the renderer's module publication service
// (Runtime/Publication/BrModulePublicationService.h): the module's program storage group, which the row records and bucket flags
// join. Each commit that changes them posts every image of the group (Module::PostProgramStorage); a frame binds the versions of
// one post, so a binding never names an instance row of another post's storage. They are not resized at the frame boundary.
// A freed instance row is reused only once every frame that may bind a post naming it completed
// (BrModulePublicationService::CompletedRootRevision).
//
// Thread model: Bind and Commit run on the material acceptance domain (MaterialManager posts them); the readback callbacks run on
// the render thread and only store what they read; BrMaterialProgramDefines, BrMaterialProgramBindingRows and
// NoteBrMaterialVoxelGeometryRows are thread-safe.

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include <BasicRenderer/Assets/ContributorProgram.h>
#include <BasicRenderer/Assets/MaterialProgramBinding.h>
#include <BasicRenderer/Diagnostics/MaterialProgramStats.h>
#include <ORGModuleServices/Modules/PublicationService.h>
#include <BasicRenderer/Assets/MaterialOverlay.h>
#include <ORGMaterials/MaterialBindingSpans.h>
#include <ORGMaterials/MaterialEvaluation.h>
#include <ORGMaterials/MaterialInstanceData.h>
#include <ORGMaterials/MaterialsModule.h>
#include <ORGMaterials/OverlaySources.h>
#include <ORGMaterials/ProgramFeedback.h>
#include <ORGMaterials/ProgramRuntime.h>
#include <ORGMaterials/ProgramSourceStore.h>
#include <ORGMaterials/Graph/MaterialCompiler.h>
#include <ORGMaterials/Graph/MaterialHlsl.h>
#include <ORGMaterials/Graph/MaterialLibrary.h>
#include <ORGMaterials/Graph/MaterialProgram.h>
#include <ORGMaterials/Graph/MaterialProviders.h>

#include "BasicRenderer/Pipeline/MaterialBinKeys.h"
#include "Integrations/Materials/Programs/BrMaterialShapes.h"
#include "Integrations/Materials/Programs/BrPaletteDisplacement.h"
#include "Interfaces/IResourceProvider.h"

namespace br::render {

	class BrModulePublicationService;

	struct PublishedRendererState;

	namespace program_res {
		// The materials module's exports (ORGMaterials/MaterialsModule.h), read by the host's shaders under these names.
		inline constexpr std::string_view Rows = ::org::materials::programs::res::Rows;
		inline constexpr std::string_view Constants = ::org::materials::programs::res::Constants;
		inline constexpr std::string_view Spans = ::org::materials::programs::res::Spans;
		inline constexpr std::string_view DynamicOffsets = ::org::materials::programs::res::DynamicOffsets;
		inline constexpr std::string_view Dynamic = ::org::materials::programs::res::Dynamic;
		inline constexpr std::string_view InstanceRecords = ::org::materials::programs::res::InstanceRecords;
		inline constexpr std::string_view Footprints = ::org::materials::programs::res::Footprints;
		// The table's own (above).
		inline constexpr std::string_view RowRecords = "Builtin::MaterialPrograms::RowRecords";
		inline constexpr std::string_view BucketFlags = "Builtin::MaterialPrograms::BucketFlags";
		// Per mesh template row, the named attribute sets programs read as streams (BrMeshStreams.h; OP8.3).
		inline constexpr std::string_view MeshStreams = "Builtin::MaterialPrograms::MeshStreams";
	} // namespace program_res

	// The displacement dispatch (stage 4c2, above): a generated file over a set of displacement cases; its define value is
	// MATERIALS_DISPLACEMENT_DISPATCH's.
	using BrMaterialDisplacementDispatch = ::org::materials::ProgramDispatch;
	inline constexpr const wchar_t* kMaterialDisplacementDispatchDefine = L"MATERIALS_DISPLACEMENT_DISPATCH";
	// The process's program sources: files under <shader source root>/generated/MaterialsPrograms (the MaterialsPrograms/ include
	// prefix, BrModuleShaderRoots.cpp), archived beside the compile manifest (<cache root>/shaders/MaterialsPrograms).
	::org::materials::ProgramSourceStore& BrMaterialProgramSources();
	// The materials module's log sink: the renderer's log.
	void BrMaterialModuleLog(::org::materials::LogLevel level, const std::string& message);
	// The dispatch over every case this process has bound (or the last preprocess's set), which the displacing passes should
	// build. Thread-safe; the first call reads the preprocess's set.
	std::shared_ptr<const BrMaterialDisplacementDispatch> BrMaterialDisplacementDispatchTarget();
	// How the table learns which dispatch the displacing passes run (the CLod host: its active displacement variant's id).
	void SetBrMaterialDisplacementDispatchActive(std::function<uint64_t()> active);

	// The coverage dispatch (OP6.3c, above): a generated file over the programmable coverages, which the passes that test coverage
	// in inline ray queries compile with (MATERIALS_COVERAGE_DISPATCH; clodHostRayMaterial.hlsli).
	using BrMaterialCoverageDispatch = ::org::materials::ProgramDispatch;
	inline constexpr const wchar_t* kMaterialCoverageDispatchDefine = L"MATERIALS_COVERAGE_DISPATCH";
	// The dispatch over every coverage case this process has bound (or the last preprocess's set); null while there is none.
	// Thread-safe; the first call reads the preprocess's set.
	std::shared_ptr<const BrMaterialCoverageDispatch> BrMaterialCoverageDispatchTarget();
	// Its defines for a ray pass's pipeline (empty without one): the dispatch, and every raster sample field (CLodRtHitDefines).
	std::vector<org::modules::PipelineShaderDefine> BrMaterialCoverageDispatchDefines();
	std::vector<org::modules::PipelineShaderDefine> BrMaterialCoverageDispatchDefines(const BrMaterialCoverageDispatch& dispatch);
	// Whether any material row is one rays see partly through (CLOD_RASTER_FLAG_RAY_TRANSLUCENT: drawn in the transparent phases, or
	// its surface transmits; D166, D168), which every pipeline tracing CLod's BVH compiles for (BR_RAY_TRANSLUCENT_ROWS,
	// clodHostRayMaterial.hlsli ClodHostRayThrough): without one, the translucency code compiles out (Materials_Cutover.md D173).
	// MaterialManager::JournalMaterialRow counts the rows; a change rebuilds the graph (RendererFrameUpdate.cpp). Thread-safe.
	inline constexpr const wchar_t* kMaterialRayTranslucentRowsDefine = L"BR_RAY_TRANSLUCENT_ROWS";
	void AddBrMaterialRayTranslucentRows(int64_t delta);
	// Content programs being compiled, before the table knows them: LastMaterialProgramStats counts their rows as pending. Thread-safe.
	void AddBrMaterialContentCompiles(int32_t delta);
	bool BrMaterialRayTranslucentRows();
	// The ray hit defines (CLodRtHitDefines): the coverage dispatch's (BrMaterialCoverageDispatchDefines), then
	// BR_RAY_TRANSLUCENT_ROWS. The preprocess compiles every ray pass for both values (ShaderArtifactCompilation.cpp).
	std::vector<org::modules::PipelineShaderDefine> BrMaterialRayHitDefines();
	std::vector<org::modules::PipelineShaderDefine> BrMaterialRayHitDefines(const BrMaterialCoverageDispatch* dispatch, bool translucentRows);

	// The evaluation defines of a program bin's key (empty for a key the table does not know).
	std::vector<org::modules::PipelineShaderDefine> BrMaterialProgramDefines(uint64_t key);
	// Whether a program bin's key takes the host's evaluation debug dimensions (MaterialProgramBinding::hostEvaluationDebug; false
	// for a key the table does not know). Thread-safe.
	bool BrMaterialProgramHasHostEvaluationDebug(uint64_t key);
	// Forward/AVBOIT (stage 6, above): the raster bucket defines of a blended program's forward slot (program index + 1; empty
	// for a slot the table does not know). Thread-safe.
	std::vector<org::modules::PipelineShaderDefine> BrMaterialProgramForwardDefines(uint32_t slot);
	// The host pipeline flags the frame's AVBOIT shading runs with (the CLod frame source sets them each frame): a forward bucket
	// goes live once its shading pipeline for them is built. Thread-safe.
	void SetBrMaterialForwardShadingFlags(uint32_t hostPipelineFlags);
	// Every host pipeline flag set a frame can run with (image-based lighting, clustered lighting, reflections: the eight
	// combinations), in a fixed order. The preprocess compiles each switchable variant for each (stage 5b), and a forward bucket
	// requests its shading pipeline for each at its first commit (stage 6b), so a settings change never waits on a build.
	std::span<const uint32_t> BrSwitchableHostPipelineFlagSets();
	// A blended program's forward bucket's raster flags (stages 6 and 6c): its slot (program index + 1), double-sided when the
	// program is two-sided, skinned for its skinned geometry key.
	uint32_t BrMaterialProgramForwardFlags(bool twoSided, bool skinned, uint32_t slot);
	// Programmable coverage (OP6.3b, above): the raster bucket defines of a coverage program's slot (program index + 1; empty for
	// a slot the table does not know), its bucket's raster flags, and the raster sample a program's coverage slice needs
	// (CLOD_RASTER_SAMPLE_* bits, CLodShaders/include/clodRasterSample.hlsli). Thread-safe.
	std::vector<org::modules::PipelineShaderDefine> BrMaterialProgramCoverageDefines(uint32_t slot);
	uint32_t BrMaterialProgramCoverageFlags(bool twoSided, bool skinned, uint32_t slot);
	uint32_t BrCoverageRasterSampleRequirements(const org::materials::graph::Program& program);
	// A program's raster key (OP6.5): the MaterialRasterFlags its metadata gives a material row, by the rule the material's
	// technique follows (PickTechnique): an alpha test does not imply two sides, as in rays.
	uint32_t BrMaterialProgramKeyFlags(bool alphaTest, bool twoSided);
	// Whether a program's coverage runs in coverage buckets: masked, programmable coverage. (A masked program does not displace.)
	bool BrMaterialProgramHasCoverageBuckets(const org::materials::graph::Program& program);
	// The preprocess: a coverage slot for a programmable coverage's program, from its bin defines, so its bucket's pipelines
	// compile ahead of a runtime (as RegisterBrMaterialForwardPrecompileSlot).
	uint32_t RegisterBrMaterialCoveragePrecompileSlot(const std::vector<org::modules::PipelineShaderDefine>& binDefines,
		const org::materials::graph::Program& program);
	// The preprocess (stage 6): a forward slot for a blended program, from its bin defines (ContentProgramBinDefines), so the
	// AVBOIT pipelines of the slot's bucket compile ahead of a runtime (their keys hold the program, not the slot). The slots are
	// this process's own; a process with a program table does not call it. Thread-safe.
	uint32_t RegisterBrMaterialForwardPrecompileSlot(const std::vector<org::modules::PipelineShaderDefine>& binDefines);
	// The preprocess: a program bin key for a written program, from its bin defines (ContentProgramBinDefines; the proxy's with
	// MATERIALS_PROGRAM_PROXY after them, as the table registers it), so its evaluation variants' defines are the runtime's
	// (BrMaterialEvaluationProgramDefines of the key with the variant's bits). The keys are this process's own, as the slots above.
	// Thread-safe.
	uint64_t RegisterBrMaterialProgramPrecompileKey(std::vector<org::modules::PipelineShaderDefine> binDefines, bool proxy);
	// The compile manifest names generated program files, which live under the shader source root of the process that bound them
	// (generated/MaterialsPrograms). Binding also archives each file beside the manifest (<cache root>/shaders/MaterialsPrograms).
	// The manifest's replay calls this first: it copies archived files missing from this process's own generated folder, so a
	// preprocessor running from another folder compiles the runtime's programs at the same logical path, under the same keys.
	// Returns the files copied.
	size_t RestoreArchivedMaterialProgramSources();
	// At a renderer's shutdown, once no material binds any more: deletes the generated files of this process's own folder that
	// nothing names (ProgramSourceStore::PruneScope::Generated). The offline compile prunes the archive, and only its own folder.
	void PruneGeneratedMaterialProgramSources();
	// The path tracer's hit groups (stage 9, above): the table's programs that are not retired, each with its index in the table
	// (MaterialsInstanceRow::program), its bin's defines (BrMaterialProgramDefines) and whether it is the proxy. revision changes
	// whenever the list does. Thread-safe; updated each commit.
	struct BrMaterialPathTraceProgram {
		uint32_t index = 0;
		std::vector<org::modules::PipelineShaderDefine> defines;
		bool proxy = false;
		bool transmits = false; // its surface can transmit (org::materials::graph::GeneratedProgram::transmits): its closest hit has the lobe
	};
	struct BrMaterialPathTracePrograms {
		uint64_t revision = 0;
		std::vector<BrMaterialPathTraceProgram> programs;
		bool transmits = false; // some program but the proxy transmits (PathTraceSceneTransmits, D136)
	};
	std::shared_ptr<const BrMaterialPathTracePrograms> BrMaterialPathTraceProgramSet();
	// Whether a material row has listed its pixels for the compose pass (an object drawing it opted into a Field source; OP7.6;
	// the row records' compose word). Once true it stays true: the frame graph gets the compose passes and their lists at the
	// first opt-in (RendererFrameUpdate.cpp) and keeps them. Thread-safe.
	bool BrMaterialComposeRowsSeen();
	// The compose pass's Field pipelines' defines (org::materials::evaluation::FieldComposeDefines): BasicRenderer's program host, its
	// compose hooks (MaterialsHost/materials_compose.hlsli) and the overlay dispatch over every registered source (written once
	// per set of sources). Empty without a registered source. Thread-safe.
	std::vector<org::modules::PipelineShaderDefine> BrMaterialComposeFieldDefines();
	// The binding table's rows the classification may read in a frame that binds `state`'s publications: the bound binding
	// table's entries (0 before the first publication, or without a program table).
	uint32_t BrMaterialProgramBindingRows(const PublishedRendererState* state);
	// Material table rows whose CLod geometry has voxels (a voxel's material is a palette entry of its mesh): a program bound to
	// one gets its voxel variant at bind. Any thread; the mesh manager calls it when it registers a static template.
	void NoteBrMaterialVoxelGeometryRows(std::span<const uint32_t> materialRows);
	// The most closures a stored pixel can have now: the live programs' with what composes over them, or any number once a contributor
	// asked for the interface that stores records. Specular IBL draws 4-closure pixels apart, and stochastic lighting those of 3 and 4.
	uint32_t BrMaxStoredClosures();
	// A contributor asked for materials.surface.write.records (BrModuleHost). Any thread.
	void NoteBrSurfaceRecordContributor();
	// Whether a bin had no pixels at the last pixel count readback (the evaluate pass's test switch BR_TEST_SKIP_EMPTY_BINS, which
	// measures what empty steps cost). Thread-safe.
	// BR_MATERIAL_PROGRAM_TABLE_MIN_CAPACITY: every published family of the materials starts at this capacity instead of its own
	// (the program table's, and the materials module's classification buffers, in bins), so content grows them (a test of growth
	// under load). 0: unset.
	uint64_t BrMaterialTableMinCapacity();
	bool BrMaterialBinWasEmpty(uint32_t bin);

	// The proxy program (stage 5c, above): its compiled program, sentinel instance and generated source; null when it does not
	// compile. Thread-safe; compiled once.
	const MaterialProgramBinding* BrMaterialProxyProgram();
	// The proxy's instance for a material's library arguments (base colour, metalness, roughness, F0, emission; textures count
	// as a dark texel). nullopt when the proxy does not compile. Thread-safe.
	std::optional<org::materials::graph::Instance> MakeBrMaterialProxyInstance(const org::materials::graph::library::OpenPBRSurfaceArguments& arguments);

	// The providers and compile options of content programs (MaterialManager's content binding, and the preprocess that warms
	// them: br::assets::PreprocessMaterialPrograms). The providers are the materials module's registry (org::materials::Providers,
	// ORGMaterials/ProviderLibrary.h) as of now: a program compiles and generates against one snapshot. EnsureBrMaterialProviders
	// registers, once, the host's own providers and the modules' provider libraries (the terrain module's, BrTerrain.h
	// RegisterBrTerrainProviders; OP8.2); ContentProgramProviders calls it.
	void EnsureBrMaterialProviders();
	std::shared_ptr<const org::materials::graph::ProviderRegistry> ContentProgramProviders();
	const org::materials::graph::CompileOptions& ContentProgramOptions();
	// The quality tier of materials that name none (Materials_Fit.md section 8): BR_MATERIAL_QUALITY=high|medium|low, read once;
	// high by default. Every named options set carries it, so a preprocess compiles for the tier it runs with.
	const org::materials::graph::BudgetPreset& MaterialQualityTier();
	// ContentProgramOptions with CompileOptions::familyMaximal: the options a material binds with when its bind policy puts it on
	// its family's maximal program (MaterialGraphSource::bindFamilyMaximal, D182). Known usage and the preprocess name them
	// kContentMaximalOptionsName.
	const org::materials::graph::CompileOptions& ContentMaximalProgramOptions();
	inline constexpr const char* kContentMaximalOptionsName = "content-maximal";
	// A generated program's bin defines, without the renderer's base defines (org::materials::evaluation::ProgramBinDefines). The
	// program's file is the caller's to write (BrMaterialProgramSources).
	std::vector<org::modules::PipelineShaderDefine> ContentProgramBinDefines(const org::materials::graph::GeneratedProgram& source);

	// RegisterContributorProgram: BasicRenderer/Assets/ContributorProgram.h (stage 11).
	using BrMaterialProgramTableStats = br::diagnostics::MaterialProgramStats;


	class BrMaterialProgramTable {
	public:
		using ResourceMap = std::unordered_map<org::ResourceIdentifier, std::shared_ptr<org::Resource>, org::ResourceIdentifier::Hasher>;
		using ResolverMap = std::unordered_map<org::ResourceIdentifier, std::shared_ptr<org::IResourceResolver>, org::ResourceIdentifier::Hasher>;
		// The program storage is `module`'s; the table's own families post through `publication` (the renderer's). Throws
		// without either.
		BrMaterialProgramTable(std::shared_ptr<BrModulePublicationService> publication, std::shared_ptr<::org::materials::Module> module);
		~BrMaterialProgramTable();

		// Registers the table's own buffers (above) under their names, as resolvers (the module exports its own).
		void AddResources(ResourceMap& resources, ResolverMap& resolvers) const;
		// The per-bin buffers hold `bins` bins (the bin buffers' capacity).
		void EnsureBinCapacity(uint32_t bins);

		// Acceptance domain. Binds the material table rows to an instance of the binding's program: the program's file is written
		// (once) under the generated program root, the instance packed, the program's bin acquired through `acquireSlot` on the
		// next Commit. Returns an error, or empty.
		std::string Bind(const MaterialProgramBinding& binding, const std::vector<uint32_t>& materialRows);

		// Acceptance domain. Content binding (docs/material/Materials_Cutover.md stage 2): binds one material row to an instance of
		// the binding's program, its textures resolved by `resolve`. A row already bound to the same program has its instance
		// repacked in place (a value or texture edit); a row bound to another program keeps it until the new one goes live.
		// With `proxy`, a row not yet live renders through the proxy program with that instance until the binding goes live.
		std::string BindRow(const MaterialProgramBinding& binding, uint32_t materialRow, const ::org::materials::ResolveProgramTexture& resolve,
			const org::materials::graph::Instance* proxy = nullptr);
		// Acceptance domain. A row with no program of its own (no description, a failed compile or bind; Materials_Cutover.md
		// stage 14b): it renders through the proxy program with this instance for good. Unbinds what the row had.
		void BindRowToProxy(uint32_t materialRow, const org::materials::graph::Instance& proxy, const ::org::materials::ResolveProgramTexture& resolve);
		// Whether the row has any binding: live, pending or a proxy instance.
		bool RowHasBinding(uint32_t materialRow) const {
			return m_liveRows.contains(materialRow) || m_rowInstances.contains(materialRow) || m_rowProxies.contains(materialRow);
		}
		// Whether a scripted binding (Bind) holds the row. Scripted binds outrank content offers: the host leaves such a row
		// alone when a content compile result or offer for it arrives, whatever the order. UnbindRow releases the row.
		bool IsScriptedRow(uint32_t materialRow) const { return m_scriptedRows.contains(materialRow); }
		// Acceptance domain. The row renders through its own variant again (its material was released, or no longer converts).
		// Its instance rows are freed for reuse.
		void UnbindRow(uint32_t materialRow);
		// Acceptance domain. The material whose row this is, given when its row lands (material ids are never reused, rows are);
		// RetireRow ends it. The overlay opt-ins find their rows by it.
		void SetRowMaterial(uint32_t materialRow, uint32_t materialID);
		// Acceptance domain. The material is no longer in use and its row may go to another: UnbindRow, and the row's dynamic
		// values go with the material.
		void RetireRow(uint32_t materialRow, uint32_t materialID);
		// Acceptance domain. A row of no material (MaterialManager::AcquirePaletteDisplacementRow): its record's displacement is the
		// largest of these rows', each times its scale, whichever of them are live.
		void SetPaletteDisplacementRow(uint32_t materialRow, PaletteRowScales rowScales);
		void RemovePaletteDisplacementRow(uint32_t materialRow);
		// Acceptance domain. The raster key of a row whose program's raster flags differ from its material's (OP6.5): `flags` are
		// the MaterialRasterFlags the program's metadata gives (BrMaterialProgramKeyFlags), nullopt when they match or the row has
		// no such program. The row's clusters draw in that key's raster bucket once its pipelines are built (the row records'
		// forwardBuckets, as forward and coverage buckets do). Uploaded with the next commit.
		void SetRowRasterKeys(uint32_t materialRow, std::optional<uint32_t> flags);
		// Acceptance domain. Sets (value) or clears (nullopt) a per-frame dynamic value of the material row: `slot` is the declaration
		// name ("material.uvOffset"). The value follows the row to whichever program it binds until RetireRow; a program without that slot ignores
		// it, and a slot never set reads the program's default. Components past the slot's type are ignored; integer and boolean
		// slots take the first component. Uploaded with the next commit.
		void SetDynamicValue(uint32_t materialRow, const std::string& slot, std::optional<std::array<float, 4>> value);
		// Acceptance domain. Sets (value) or clears (nullopt) a per-instance value of one object: `objectId` is its stable scene
		// id (Components::StableSceneID, what the visibility buffer's instance carries), `slot` the declaration name
		// ("instance.tint"). Every program with that slot reads the value on the object's pixels, whichever material binds it;
		// others ignore it. Values are encoded as SetDynamicValue's. Uploaded with the next commit.
		void SetInstanceValue(uint64_t objectId, const std::string& slot, std::optional<std::array<float, 4>> value);
		// Acceptance domain. Sets (binding) or clears (null) one object's overlay opt-in (ORGMaterials/OverlaySources.h; OP7.1): its
		// pixels compose the binding's source with its weight policy in the compose pass, whichever program draws them (OP7.6).
		// `materialIDs`: the materials the object draws, in use or not, whose rows' pixels the classification lists for that pass
		// while an object drawing them opts in (the row records' compose word). No program changes and nothing compiles. False (and nothing set)
		// when the source is not registered (MaterialOverlaySources). Uploaded with the next commit.
		bool SetInstanceOverlay(uint64_t objectId, const ::org::materials::OverlayBinding* binding, std::span<const uint32_t> materialIDs);

		// Acceptance domain, after a commit: the rows whose drawn shape follows time or changed with that commit's post
		// (BrMaterialShapes.h), when any did since the last call or the rows that follow time or displace are not the same.
		std::optional<MaterialShapeChanges> TakeShapeChanges() { return std::exchange(m_shapeChanges, std::nullopt); }

		// Acceptance domain, after a commit: the bound that culling adds to the bounds of what draws each material row, object units, for
		// every row with one, when any changed since the last call. A displacement that waits for its pipelines counts already, so the
		// bounds hold the surface when it goes live. Palettes' displacement rows are among them.
		std::optional<std::vector<std::pair<uint32_t, float>>> TakeDisplacementBounds() { return std::exchange(m_changedDisplacementBounds, std::nullopt); }

		// Where the footprints go: (streaming texture id, log2 UV per pixel) pairs, called on the acceptance domain from Commit.
		using FootprintSink = std::function<void(std::span<const std::pair<uint32_t, float>>)>;
		void SetFootprintSink(FootprintSink sink) { m_footprintSink = std::move(sink); }
		// Any thread. Live rows whose textures have not had their first footprint yet: a readback asked for after the row went
		// live has not shown it, and two such readbacks have not passed without it (a row off screen). Readiness waits for them,
		// since until then a streamed texture holds only its bootstrap mip.
		uint32_t AwaitingFootprintRows() const { return m_footprintFeedback.AwaitingRows(); }
		// The per-bin pixel counts the classification writes (Materials::Evaluation::PixelCounts, the materials module's), read back
		// for coalescing through the family's resolver (the newest published version).
		void SetPixelCountResolver(std::shared_ptr<org::IResourceResolver> counts) { m_pixelCounts = std::move(counts); }
		// The hit classification's per-bin counts (the reflection hits'), read back beside the pixel counts: their bins with hits
		// and their total are logged when they change (a launch's reflection workload, which the gate compares launches by).
		void SetHitCountResolver(std::shared_ptr<org::IResourceResolver> counts) { m_hitCounts = std::move(counts); }

		using Stats = BrMaterialProgramTableStats;
		Stats GetStats() const;

		// Acceptance domain, each snapshot commit, before the bins are counted: acquires new programs' bins,
		// requests their pipelines, makes bindings live whose program is built and whose bin `published` names, uploads what
		// changed, grows the pool from the last demand read back and asks for the next.
		// A program with no instance for 600 commits (BR_MATERIAL_PROGRAM_RETIRE_COMMITS) is retired: its bin goes back through `releaseSlot`.
		// Forward buckets (stage 6): `acquireBucket` and `releaseBucket` take raster flags; `publishedBuckets` are the published
		// state's raster bucket flags, by bucket index.
		struct RasterBuckets {
			std::function<unsigned(uint32_t)> acquireBucket;
			std::function<void(uint32_t)> releaseBucket;
			std::span<const uint32_t> publishedBuckets;
		};
		void Commit(const std::function<unsigned(MaterialBinKey)>& acquireSlot, const std::function<void(MaterialBinKey)>& releaseSlot,
			const std::function<bool(MaterialBinKey)>& published, const RasterBuckets& buckets);

	private:
		struct Program;
		struct PendingBinding {
			uint32_t program = 0;
			::org::materials::InstanceHandle instance;
			std::vector<uint32_t> materialRows;
		};
		// The proxy program's table entry, made at the first content bind (UINT32_MAX: none, or it does not compile).
		void EnsureProxyProgram();
		void ReleaseRowProxy(uint32_t materialRow);
		// Forward buckets (stages 6 and 6c): acquired, requested, live or released per program and geometry key; BucketFlags kept to
		// the published buckets.
		void CommitForwardBuckets(const RasterBuckets& buckets);
		// Coverage buckets (OP6.3b): acquired, requested, live or released per program and geometry key.
		void CommitCoverageBuckets(const RasterBuckets& buckets);
		// Key buckets (OP6.5): the raster buckets of the rows' program keys (SetRowRasterKeys), held while a row names them.
		void CommitKeyBuckets(const RasterBuckets& buckets);
		// The programs the path tracer gives hit groups (BrMaterialPathTraceProgramSet), published when they change.
		void PublishPathTracePrograms();
		void Upload();
		// Gives each instance row the dynamic values of the material row that binds it (the runtime packs the records).
		void GiveDynamicValues();
		// A module readback request (ORGMaterials/ProgramFeedback.h) copying a family's newest version after the graph (its resolver's
		// resolution); refused without the service. With `fillAfter`, the copy's submission then sets every word to it.
		::org::materials::WordsReadback::Request ReadbackRequest(const std::shared_ptr<org::IResourceResolver>& resolver,
			std::optional<uint32_t> fillAfter = {}) const;
		// The GPU-modified footprint words' next version, posted only when the feedback grows: every word empty, at its size.
		void PostFootprints();
		// A displacing row's height textures asked for at once, at bind and when it goes live, rather than after a readback: until
		// a footprint arrives, the surface dices from its height's bootstrap mip.
		void ReportDisplacementTextures(::org::materials::InstanceHandle instance);
		// Rows noted with voxel geometry since the last commit: the programs bound to them want their voxel variant.
		void TakeVoxelGeometryRows();
		void WantVoxelVariant(uint32_t programIndex);
		// The table entry of the binding's program, its file written once; UINT32_MAX with `error` set on failure.
		// With `compose`, the entry is a compose variant (OP7.4): its bins compose the instance's overlay over those sources.
		uint32_t EnsureProgram(const MaterialProgramBinding& binding, std::string& error);
		// Instances are reference counted: a pending binding, a row's target (BindRow) and a row's live binding each hold a use.
		// The last use frees the row (MaterialInstancePool::Remove) and counts down its program's instances. The table keeps the
		// runtime's handles and writes their rows into the binding words.
		::org::materials::InstanceHandle AddInstance(uint32_t programIndex, const MaterialProgramBinding& binding, const ::org::materials::ResolveProgramTexture& resolve);
		// Gives the runtime the ranges of the renderer's displacement scales (orgm.displacement_scale, terrain.displacement_scale),
		// which the displacement bounds follow: the settings now. Called before a program registers and at every commit.
		void UpdateHostValueRanges();
		// Coalescing (stage 5d, above): whether the host made a binding into a program live, and whether a parent's geometry
		// variants are live where a child's are.
		bool ProgramLive(uint32_t programIndex) const;
		bool CoversVariants(uint32_t parent, uint32_t child) const;
		// The bin an instance of `program` closing `closed` lists under: the program's, or its gate bin for them, acquired here
		// when it is new. UINT32_MAX until that one is published.
		uint32_t LiveBinFor(Program& program, uint32_t closed, const std::function<unsigned(MaterialBinKey)>& acquireSlot,
			const std::function<bool(MaterialBinKey)>& published);
		// Moves the live rows whose instance was repacked in place to the bin of the gates it closes now.
		void RebinRepackedRows(const std::function<unsigned(MaterialBinKey)>& acquireSlot, const std::function<bool(MaterialBinKey)>& published);
		// Moves a row's live binding to a new instance of program `program` in its bin.
		void MoveLiveRow(uint32_t materialRow, ::org::materials::InstanceHandle instance, uint32_t program);
		void RequestPixelCountReadback();
		// The last pixel counts read back: per-program pixels, coalescing decisions, and the rows they move.
		void Coalesce();
		void AddInstanceUse(::org::materials::InstanceHandle instance);
		void ReleaseInstanceUse(::org::materials::InstanceHandle instance);
		void DropPendingRow(uint32_t materialRow);

		::org::materials::ProgramRuntime m_runtime;
		std::vector<std::unique_ptr<Program>> m_programs; // by the runtime's program index
		std::vector<PendingBinding> m_pending;
		struct RowInstance { uint32_t program = 0; ::org::materials::InstanceHandle instance; };
		std::unordered_map<uint32_t, RowInstance> m_rowInstances; // content bindings by material row (BindRow): the latest target
		std::unordered_map<uint32_t, ::org::materials::InstanceHandle> m_liveRows;   // material row -> the instance its binding words name
		std::unordered_map<uint32_t, ::org::materials::InstanceHandle> m_rowProxies; // material row -> its proxy instance, while it is bound
		std::unordered_set<uint32_t> m_scriptedRows; // material rows a scripted binding (Bind) holds, until UnbindRow
		struct ObjectOverlay {
			std::string source;              // the source it opts into
			std::vector<uint32_t> materials; // the ids of the materials it draws
		};
		std::unordered_map<uint64_t, ObjectOverlay> m_objectOverlays; // opted-in object -> its source and materials
		std::unordered_map<uint32_t, std::map<std::string, uint32_t>> m_composeMaterials; // material id -> per source, opted-in objects drawing it
		std::unordered_map<uint32_t, uint32_t> m_materialRows; // material id -> its row, while in use (SetRowMaterial)
		uint32_t m_proxyProgram = UINT32_MAX;
		bool m_proxyTried = false;
		std::unordered_map<uint32_t, ::org::materials::ProgramRuntime::Values> m_dynamicValues; // per material row, until RetireRow
		std::vector<uint32_t> m_bindingWords; // 2 per material row
		// The rows whose program can change the drawn shape (a displacement, a coverage the program runs or that reads a per-frame
		// value), with what their shape depends on, as of the last post.
		struct RowShape {
			std::vector<uint32_t> key; // program, instance, repacks, displacement entry, buckets, the values its slices read
			bool timed = false;
			float bound = 0.0f;
			bool operator==(const RowShape&) const = default;
		};
		std::unordered_map<uint32_t, RowShape> m_rowShapes;
		std::unordered_map<uint32_t, uint32_t> m_rowRepacks; // material row: how often its instance was repacked in place
		std::unordered_set<uint32_t> m_repackedRows;         // repacked since their bin was last chosen (RebinRepackedRows)
		std::unordered_set<uint64_t> m_shapeObjects;         // objects whose per-instance values a coverage slice reads changed
		std::optional<MaterialShapeChanges> m_shapeChanges;  // until TakeShapeChanges
		void NoteShapes(std::unordered_map<uint32_t, RowShape> shapes);
		std::vector<uint32_t> m_binRecordWords; // per bin (the bin buffers' capacity), from the runtime's BinRecordWords
		bool m_dirty = false;

		// One binding per material row, read as uint4: instance row + 1 (0: none), bin, Reyes bin, voxel bin (~0: none).
		struct BindingEntry { uint32_t instance = 0, bin = 0, reyesBin = UINT32_MAX, voxelBin = UINT32_MAX; };
		// Per material row: (displacement case, instance row, UV set, bound) while its displacement is live (stage 4c2, OP6.4).
		struct DisplacementEntry { uint32_t displacementCase = 0, instanceRow = 0, uvSet = 0; float bound = 0.0f; };
		// Per material row: its forward buckets + 1 for unskinned and skinned geometry, or 0 (stage 6c).
		struct ForwardBucketEntry { uint32_t unskinned = 0, skinned = 0; };
		// Per material row: its program's coverage case and the raster sample it reads, while bound to a programmable coverage
		// (OP6.3c).
		struct CoverageEntry { uint32_t coverageCase = 0, sample = 0; };
		// A material row's record (above; materials_row_record.hlsli's BrMaterialRowRecord).
		struct RowRecord {
			BindingEntry binding;
			uint32_t proxyRow = 0;
			uint32_t rayHitBin = UINT32_MAX;
			DisplacementEntry displacement;
			ForwardBucketEntry forwardBuckets;
			CoverageEntry coverage;
			uint32_t compose = 0;  // 1: an object drawing the row opted into a Field source (OP7.6)
			uint32_t closedGates = 0; // the gates its instance closes (ProgramRuntime::ClosedGates; D193 (b))
		};
		static_assert(sizeof(RowRecord) == 64u);
		// The table's families in the module's program storage group (above).
		enum HostFamily : uint32_t { kRowRecords, kBucketFlags, kMeshStreams, kHostFamilyCount };
		std::unordered_map<uint32_t, PaletteRowScales> m_paletteDisplacementRows; // SetPaletteDisplacementRow
		std::vector<std::pair<uint32_t, float>> m_displacementBounds; // by material row, as of the last post (TakeDisplacementBounds)
		std::optional<std::vector<std::pair<uint32_t, float>>> m_changedDisplacementBounds; // until TakeDisplacementBounds
		void NoteDisplacementBounds(std::vector<DisplacementEntry> live);
		uint64_t m_meshStreamsRevision = 0; // BrMeshStreamsRevision at the last post
		std::shared_ptr<BrModulePublicationService> m_publication;
		std::shared_ptr<::org::materials::Module> m_module;
		std::array<org::modules::IModulePublicationService::FamilyId, kHostFamilyCount> m_hostFamilies{};
		std::array<std::shared_ptr<org::IResourceResolver>, kHostFamilyCount> m_hostResolvers;
		uint64_t m_storagePosts = 0;
		::org::materials::FootprintFeedback m_footprintFeedback; // the buffer's words, its readback, the rows awaiting a footprint
		::org::materials::RecordPoolGrowth m_recordPoolGrowth;   // the cursor's readback and the pool's next size
		FootprintSink m_footprintSink;
		struct WordsReadback {
			std::mutex mutex;
			std::vector<uint32_t> words;
			bool fresh = false;
			std::atomic<bool> inFlight{ false };
		};
		std::shared_ptr<org::IResourceResolver> m_pixelCounts;
		std::shared_ptr<WordsReadback> m_pixelReadback;
		uint32_t m_commitsSincePixelReadback = 0;
		std::array<uint32_t, 4> m_loggedPixelKey{}; // the bins-with-pixels summary last logged
		std::array<uint32_t, 3> m_loggedGateBins{}; // the gate bins' summary last logged (Upload)
		std::shared_ptr<org::IResourceResolver> m_hitCounts;
		std::shared_ptr<WordsReadback> m_hitReadback = std::make_shared<WordsReadback>();
		std::pair<uint32_t, uint64_t> m_loggedHits{}; // the reflection hits' bins and total last logged
		void LogHitCounts();
		// A forward entry's bit: the row is held in the bucket, not drawn (clodHostMaterial.hlsli BR_MATERIAL_FORWARD_BUCKET_HELD).
		static constexpr uint32_t kForwardBucketHeld = 0x80000000u;
		uint32_t m_forwardHeldRows = 0;
		bool m_skinnedGeometry = false; // a published bucket has been skinned: programs acquire their skinned forward buckets
		std::vector<uint32_t> m_pathTraceProgramKey;                         // the programs last published for the path tracer
		std::vector<uint32_t> m_publishedBucketFlags; // per published raster bucket: its flags (the group's BucketFlags)
		uint32_t m_rayHitLiveRows = 0;                                      // rows the last upload lists for the hit classification
		uint32_t m_forwardLiveRows = 0;                                     // rows the last upload moved to a forward bucket
		uint32_t m_coverageLiveRows = 0;                                    // rows the last upload moved to a coverage bucket
		uint32_t m_keyLiveRows = 0;                                         // rows the last upload moved to a key bucket
		// Key buckets (OP6.5): by raster flags (the program key, with MaterialRasterFlagsSkinned for skinned geometry). Plain
		// flags, no program slot: a key bucket is the bucket every material with those flags draws in, and its pipelines are
		// every raster's, as a coverage bucket's.
		struct KeyBucket {
			bool acquired = false;
			uint32_t bucket = UINT32_MAX; // its index in the published buckets once its pipelines are built
			std::array<org::modules::ModulePipeline, 2> visibility; // without and with CLOD_RASTER_SINGLE_VIEW
			org::modules::ModulePipeline shadow, software, softwareShadow;
			bool Ready() const {
				return visibility[0].Ready() && visibility[1].Ready() && shadow.Ready() && software.Ready() && softwareShadow.Ready();
			}
		};
		std::map<uint32_t, KeyBucket> m_keyBuckets;
		std::unordered_map<uint32_t, uint32_t> m_rowKeyFlags; // material row: its program key (SetRowRasterKeys)
		uint64_t m_activeDisplacementDispatch = 0; // the dispatch the displacing passes ran at the last commit
		uint32_t m_displacementLiveRows = 0;       // rows the last upload marked live
		uint64_t m_loggedDisplacementDispatch = 0; // the dispatch the live-rows log last named
	};

} // namespace br::render
