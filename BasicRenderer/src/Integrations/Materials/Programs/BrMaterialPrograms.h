#pragma once
// Compiled material programs in BasicRenderer (docs/material/Materials_Program_Bins.md): the program table, the bins keyed by
// compiled program, and the content-sized record pool.
//
// A program bin is a slot of the MaterialManager's bin registry (MaterialBinRegistry) under a program key, kMaterialProgramBinFlag with
// the program's index in this table in the low bits. It is published with the other slots (PublishedMaterialState), so the
// module's classification sizes, scans and lists it, and the Evaluate pass runs it with the program's defines
// (BrMaterialProgramDefines: materials::evaluation::ProgramBinDefines). Pixels reach the bin through a binding: a material table
// row bound to a program instance is listed under the program's bin (shaders/host/materials/materials_classify.hlsli).
//
// A binding goes live only when its program's pipeline is built and its bin is published. Until then the row renders through the
// proxy program (stage 5c; docs/material/Materials_Cutover.md): one built-in program, compiled at startup and warmed by the
// preprocess, that writes a constant surface from a small instance per material (BrMaterialProxyProgram,
// MakeBrMaterialProxyInstance). Every number is instance data, so all materials share it. A row whose proxy is not built yet, or
// that has no proxy instance, renders as it did (its own variant's bin). A row already live on another program keeps that one.
//
// The table owns, and registers with the MaterialManager's resources (those up to InstanceRecords, and Displacement, ForwardBuckets,
// RayHitBins and ProxyRows, as resolvers of the renderer's module publication service, below):
//   Materials::Programs::Bindings   uint4 per material table row: (instance row + 1, bin, Reyes bin, voxel bin); 0 = not bound,
//                                   ~0 = the program has no bin for that geometry yet
//   Materials::Programs::Rows       MaterialsInstanceRow per instance
//   Materials::Programs::Constants  the constant pool, 16 bytes a row
//   Materials::Programs::Spans      MaterialBindingSpanEntry per binding role of an instance
//   Materials::Programs::DynamicOffsets  uint per instance: the first row of its per-frame dynamic record in Dynamic, or ~0
//   Materials::Programs::Dynamic    the per-frame dynamic records (Materials/MaterialDynamicRecord.h: presence mask, then the
//                                   data in the program's per-frame layout), from SetDynamicValue (stage 3d), and the
//                                   per-instance records (in the program's per-instance layout), from SetInstanceValue (3d2)
//   Materials::Programs::InstanceRecords  the per-instance records' table by (object id, program) (MaterialDynamicRecord.h)
//   Materials::Programs::Footprints  the footprint feedback words (MaterialsShaders/include/materialFootprint.hlsli): per instance
//                                   row, the finest log2 footprint of each coordinate base its program reports (stage 3e)
//   Materials::Programs::Displacement  uint2 per material table row: (displacement case, instance row) while the row's Reyes
//                                   patches displace through its program (stage 4c2, below); (0, 0): the fixed row displaces
//   Materials::Programs::ForwardBuckets  uint2 per material table row: its program's forward raster buckets + 1 for unskinned
//                                   and skinned geometry, while the row is live on a blended program with that bucket live
//                                   (stages 6 and 6c, below); 0: the row's own
//   Materials::Programs::BucketFlags  uint per published raster bucket: its MaterialRasterFlags (the remap's skinned key)
//   Materials::Programs::RayHitBins  uint per material table row: the bin its reflection ray hits list under while the row is
//                                   live on a program whose ray hit variant is built (stage 7, below); ~0: the fixed hit shade
//   Materials::Programs::ProxyRows  uint per material table row: its proxy instance row + 1, or 0 (stage 9, below)
//   Materials::Evaluation::BinRecordWords, RecordBases   per bin (sized with the registry's slots)
//   the record pool and its cursor  (materials::surface::RecordPool, RecordCursor), kept across frames: the pool grows to the
//                                   words frames ask for (the cursor read back after the graph), never shrinks.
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
// Reyes displacement (stage 4c2; docs/material/Materials_Cutover.md): a program with a displacement output (one that reads its
// height through one UV set: GeneratedProgram::displacementUvSet) is a displacement case, numbered by the low 32 bits of its
// file's content key. The table keeps the displacement dispatch: a generated file (MaterialsPrograms/d_<id>.hlsli, id a hash of
// its text) over every case this process has bound, which the host's displacing passes compile with
// (MATERIALS_DISPLACEMENT_DISPATCH; clodProgramDisplacement.hlsli). The set only grows in a process, and starts from the set the
// last preprocess wrote (WriteContentDisplacementDispatch), so a warm launch starts with the dispatch the preprocess compiled.
// The passes build a new dispatch in the background and report which one they run (SetBrMaterialDisplacementDispatchActive);
// the table marks a row's displacement live (Materials::Programs::Displacement) only while the active dispatch has its case and
// the program's Reyes variant is live, so the dicing and the program's Reyes fetch switch together. A displacing program's
// Reyes variant is made when it is first bound, not on demand. Until a row's displacement is live it is not displaced: Reyes
// displaces content only through programs (stage 14b; terrain by its own heights).
//
// Coalescing (stage 5d; docs/material/Materials_Fit.md §9): every 8 commits the table reads the per-bin pixel counts back
// (Materials::Evaluation::PixelCounts). A live content program of a coalescing family whose bin had 1 to 8,191 pixels at two
// readbacks in a row (BR_MATERIAL_COALESCE_PIXELS; 0 turns coalescing off) moves its live rows to its smallest live superset
// in the family: fewest extra optional inputs, then the lowest hash, its geometry variants live where the child's are, neither
// displacing. A moved row gets an instance of the parent built from its family block and bindings (the neutral values in the
// absent inputs), so the child's bin runs empty. The child keeps its instances and its bin; the coalescing stays until the
// row rebinds (a coalesced bin's pixels are not counted apart). A program that is a parent does not coalesce, and a coalesced one
// is no parent. A row waiting for its program also renders through such a parent, before the constant proxy. Test switch:
// BR_TEST_COALESCE_ALL=1 coalesces every family member with a parent, whatever its pixels (the image check).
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
// geometry moved into the bucket (Materials::Programs::ForwardBuckets, read by clodHostMaterial.hlsli's ClodHostRasterBucket).
// Until then, and for rows on the proxy, the row's clusters keep their own bucket and the fixed resolve.
//
// Ray-traced reflections (stage 7; docs/material/Materials_Cutover.md): the table requests every program's ray hit variant
// (kMaterialProgramRayHitGeometry, PSO_CLOD_RAY_HIT) at its first commit. The preprocess compiles it for every program and the
// proxy. Once built, each row live on the program lists its hits under the program's bin in the hit classification
// (Materials::Programs::RayHitBins, read by materials_classify.hlsli under MATERIALS_HOST_RAY_HITS). The variant evaluates the
// kernel at the hit with ray-cone derivatives and stores layout 7 in the hit surface (Integrations/Materials/Evaluation
// BrMaterialEvaluation.h). Other hits keep the fixed hit shade.
//
// Path tracer (stage 9; docs/material/Materials_Cutover.md): the path tracer gives each program a hit group of its own
// (Lighting/PathTracing/PathTracePrograms.h). The table publishes its programs for it (BrMaterialPathTraceProgramSet). A row
// keeps its proxy instance after its binding goes live (Materials::Programs::ProxyRows): the path tracer shades the row through
// the proxy's hit group while its own program has no hit group in the state object yet.
//
// Texture streaming (stage 3e) is a client of the footprint feedback: every 8 commits the table reads the footprints back, resets
// them, and turns each (instance row, base) into its textures' footprints with the program's feedback plan (SlabCore
// MaterialFeedback.h: per role, its base and log2 offset, the offsets evaluated per instance when bound). A role with no base
// takes the finest of its instance's bases. The footprint sink (MaterialManager: TextureStreamingManager::ReportTextureFootprints)
// receives them as (streaming texture id, footprint).
//
// The module's program runtime (::materials::ProgramRuntime; Materials_Overhaul_Plan.md §11.1, OP6b.2) holds the programs by
// content key, their instance rows and reference counts, retirement, and the dynamic and per-instance values; the table keeps
// what depends on material rows, geometry variants and consumers' pipelines, indexed by the runtime's program index.
//
// Publication (OP6b.2b): the binding table, the runtime's storage (rows, constant blocks, spans, value records) and the row
// records that name instance rows (Displacement, ForwardBuckets, RayHitBins, ProxyRows) are one group of the renderer's module
// publication service (Runtime/Publication/BrModulePublicationService.h). Each commit that changes them posts every image of the
// group; a frame binds the versions of one post, so a binding never names an instance row of another post's storage. They are
// not resized at the frame boundary. A freed instance row is reused only after kInstanceGraceCommits commits: frames still bind
// older posts for a few frames, and the footprint words they write per instance row are read back a few frames later.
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
#include <vector>

#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include <BasicRenderer/Assets/ContributorProgram.h>
#include <BasicRenderer/Assets/MaterialProgramBinding.h>
#include <BasicRenderer/Diagnostics/MaterialProgramStats.h>
#include <BasicRenderer/Extensions/Resources/DynamicStructuredBuffer.h>
#include <ORGModuleServices/Modules/PublicationService.h>
#include <Materials/MaterialBindingSpans.h>
#include <Materials/MaterialInstanceData.h>
#include <Materials/ProgramRuntime.h>
#include <SlabCore/MaterialCompiler.h>
#include <SlabCore/MaterialHlsl.h>
#include <SlabCore/MaterialLibrary.h>
#include <SlabCore/MaterialProgram.h>
#include <SlabCore/MaterialProviders.h>

#include "BasicRenderer/Pipeline/MaterialBinKeys.h"
#include "Interfaces/IResourceProvider.h"

namespace br::render {

	struct PublishedRendererState;

	namespace program_res {
		inline constexpr const char* Bindings = "Materials::Programs::Bindings";
		inline constexpr const char* Rows = "Materials::Programs::Rows";
		inline constexpr const char* Constants = "Materials::Programs::Constants";
		inline constexpr const char* Spans = "Materials::Programs::Spans";
		inline constexpr const char* DynamicOffsets = "Materials::Programs::DynamicOffsets";
		inline constexpr const char* Dynamic = "Materials::Programs::Dynamic";
		inline constexpr const char* InstanceRecords = "Materials::Programs::InstanceRecords";
		inline constexpr const char* Footprints = "Materials::Programs::Footprints";
		inline constexpr const char* Displacement = "Materials::Programs::Displacement";
		inline constexpr const char* ForwardBuckets = "Materials::Programs::ForwardBuckets";
		inline constexpr const char* BucketFlags = "Materials::Programs::BucketFlags";
		inline constexpr const char* RayHitBins = "Materials::Programs::RayHitBins";
		inline constexpr const char* ProxyRows = "Materials::Programs::ProxyRows";
		// Fixed-path work per consumer (stage 14a; include/materials/oldPathCounters.hlsli): kOldPathCounterWords uints.
		inline constexpr const char* OldPathCounters = "Materials::Programs::OldPathCounters";
	} // namespace program_res
	inline constexpr uint32_t kOldPathCounterWords = 8u;
	// A footprint finer than any texture's top mip (log2 UV per pixel): streaming clamps it to mip 0 (D13).
	inline constexpr float kFinestFootprint = -32.0f;

	// The displacement dispatch (stage 4c2, above): a generated file over a set of displacement cases.
	struct BrMaterialDisplacementDispatch {
		uint64_t id = 0;                    // a hash of the file's text, never 0
		std::string includePath;            // "MaterialsPrograms/d_<id>.hlsli"
		std::vector<uint32_t> cases;        // sorted
		std::wstring defineValue;           // the quoted include path, MATERIALS_DISPLACEMENT_DISPATCH's value
	};
	inline constexpr const wchar_t* kMaterialDisplacementDispatchDefine = L"MATERIALS_DISPLACEMENT_DISPATCH";
	// Whether a generated program is a displacement case, and its case (0: not one).
	uint32_t BrMaterialDisplacementCase(const slab::mg::GeneratedProgram& source);
	// The dispatch over every case this process has bound (or the last preprocess's set), which the displacing passes should
	// build. Thread-safe; the first call reads the preprocess's set.
	std::shared_ptr<const BrMaterialDisplacementDispatch> BrMaterialDisplacementDispatchTarget();
	// How the table learns which dispatch the displacing passes run (the CLod host: its active displacement variant's id).
	void SetBrMaterialDisplacementDispatchActive(std::function<uint64_t()> active);
	// The preprocess: the dispatch over the displacement cases among `sources` (their files already written), written beside the
	// compile manifest as the set a runtime starts with. Null with `error` set when a file cannot be written.
	std::shared_ptr<const BrMaterialDisplacementDispatch> WriteContentDisplacementDispatch(std::span<const slab::mg::GeneratedProgram> sources,
		std::string& error);

	// The evaluation defines of a program bin's key (empty for a key the table does not know).
	std::vector<org::modules::PipelineShaderDefine> BrMaterialProgramDefines(uint64_t key);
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
	// The preprocess (stage 6): a forward slot for a blended program, from its bin defines (WriteContentProgramSource's), so the
	// AVBOIT pipelines of the slot's bucket compile ahead of a runtime (their keys hold the program, not the slot). The slots are
	// this process's own; a process with a program table does not call it. Thread-safe.
	uint32_t RegisterBrMaterialForwardPrecompileSlot(const std::vector<org::modules::PipelineShaderDefine>& binDefines);
	// The compile manifest names generated program files, which live under the shader source root of the process that bound them
	// (generated/MaterialsPrograms). Binding also archives each file beside the manifest (<cache root>/shaders/MaterialsPrograms).
	// The manifest's replay calls this first: it copies archived files missing from this process's own generated folder, so a
	// preprocessor running from another folder compiles the runtime's programs at the same logical path, under the same keys.
	// Returns the files copied.
	size_t RestoreArchivedMaterialProgramSources();
	// The path tracer's hit groups (stage 9, above): the table's programs that are not retired, each with its index in the table
	// (MaterialsInstanceRow::program), its bin's defines (BrMaterialProgramDefines) and whether it is the proxy. revision changes
	// whenever the list does. Thread-safe; updated each commit.
	struct BrMaterialPathTraceProgram {
		uint32_t index = 0;
		std::vector<org::modules::PipelineShaderDefine> defines;
		bool proxy = false;
	};
	struct BrMaterialPathTracePrograms {
		uint64_t revision = 0;
		std::vector<BrMaterialPathTraceProgram> programs;
	};
	std::shared_ptr<const BrMaterialPathTracePrograms> BrMaterialPathTraceProgramSet();
	// The binding table's rows the classification may read in a frame that binds `state`'s publications: the bound binding
	// table's entries (0 before the first publication, or without a program table).
	uint32_t BrMaterialProgramBindingRows(const PublishedRendererState* state);
	// Material table rows whose CLod geometry has voxels (a voxel's material is a palette entry of its mesh): a program bound to
	// one gets its voxel variant at bind. Any thread; the mesh manager calls it when it registers a static template.
	void NoteBrMaterialVoxelGeometryRows(std::span<const uint32_t> materialRows);
	// Whether a live program stores 4-closure pixels (the specular IBL pass draws them apart, with the 4-closure surface).
	bool BrMaterialProgramsHaveFourClosures();
	// Whether a bin had no pixels at the last pixel count readback (the evaluate pass's test switch BR_TEST_SKIP_EMPTY_BINS, which
	// measures what empty steps cost; Materials_Cutover.md P1). Thread-safe.
	bool BrMaterialBinWasEmpty(uint32_t bin);

	// The proxy program (stage 5c, above): its compiled program, sentinel instance and generated source; null when it does not
	// compile. Thread-safe; compiled once.
	const MaterialProgramBinding* BrMaterialProxyProgram();
	// The proxy's instance for a material's library arguments (base colour, metalness, roughness, F0, emission; textures count
	// as a dark texel). nullopt when the proxy does not compile. Thread-safe.
	std::optional<slab::mg::Instance> MakeBrMaterialProxyInstance(const slab::mg::library::OpenPBRSurfaceArguments& arguments);

	// The providers and compile options of content programs (MaterialManager's content binding, and the preprocess that warms
	// them: br::assets::PrecompileContentMaterialPrograms).
	slab::mg::ProviderRegistry& ContentProgramProviders();
	const slab::mg::CompileOptions& ContentProgramOptions();
	// Writes a generated program's file to this process's generated folder and to the archive beside the compile manifest, as
	// a binding does, and returns the program bin's shader defines without the renderer's base defines
	// (materials::evaluation::ProgramBinDefines); empty with `error` set when the file cannot be written.
	std::vector<org::modules::PipelineShaderDefine> WriteContentProgramSource(const slab::mg::GeneratedProgram& source, std::string& error);

	// RegisterContributorProgram: BasicRenderer/Assets/ContributorProgram.h (stage 11).
	using BrMaterialProgramTableStats = br::diagnostics::MaterialProgramStats;


	class BrMaterialProgramTable {
	public:
		using ResourceMap = std::unordered_map<org::ResourceIdentifier, std::shared_ptr<org::Resource>, org::ResourceIdentifier::Hasher>;
		using ResolverMap = std::unordered_map<org::ResourceIdentifier, std::shared_ptr<org::IResourceResolver>, org::ResourceIdentifier::Hasher>;
		// The published storage's families post through `publication` (the renderer's; throws without one).
		explicit BrMaterialProgramTable(std::shared_ptr<org::modules::IModulePublicationService> publication);
		~BrMaterialProgramTable();

		// Registers the table's buffers (above) under their names: the published ones as resolvers, the rest as resources.
		void AddResources(ResourceMap& resources, ResolverMap& resolvers) const;
		// Frames shared by the group's versions before a freed instance row is reused (above).
		static constexpr uint32_t kInstanceGraceCommits = 8u;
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
		std::string BindRow(const MaterialProgramBinding& binding, uint32_t materialRow, const ::materials::ResolveProgramTexture& resolve,
			const slab::mg::Instance* proxy = nullptr);
		// Acceptance domain. A row with no program of its own (no description, a failed compile or bind; Materials_Cutover.md
		// stage 14b): it renders through the proxy program with this instance for good. Unbinds what the row had.
		void BindRowToProxy(uint32_t materialRow, const slab::mg::Instance& proxy, const ::materials::ResolveProgramTexture& resolve);
		// Whether the row has any binding: live, pending or a proxy instance.
		bool RowHasBinding(uint32_t materialRow) const {
			return m_liveRows.contains(materialRow) || m_rowInstances.contains(materialRow) || m_rowProxies.contains(materialRow);
		}
		// Acceptance domain. The row renders through its own variant again (its material was released, or no longer converts).
		// Its instance rows are freed for reuse.
		void UnbindRow(uint32_t materialRow);
		// Acceptance domain. Sets (value) or clears (nullopt) a per-frame dynamic value of the material row: `slot` is the declaration
		// name ("material.uvOffset"). The value follows the row to whichever program it binds; a program without that slot ignores
		// it, and a slot never set reads the program's default. Components past the slot's type are ignored; integer and boolean
		// slots take the first component. Uploaded with the next commit.
		void SetDynamicValue(uint32_t materialRow, const std::string& slot, std::optional<std::array<float, 4>> value);
		// Acceptance domain. Sets (value) or clears (nullopt) a per-instance value of one object: `objectId` is its stable scene
		// id (Components::StableSceneID, what the visibility buffer's instance carries), `slot` the declaration name
		// ("instance.tint"). Every program with that slot reads the value on the object's pixels, whichever material binds it;
		// others ignore it. Values are encoded as SetDynamicValue's. Uploaded with the next commit.
		void SetInstanceValue(uint64_t objectId, const std::string& slot, std::optional<std::array<float, 4>> value);

		// Where the footprints go: (streaming texture id, log2 UV per pixel) pairs, called on the acceptance domain from Commit.
		using FootprintSink = std::function<void(std::span<const std::pair<uint32_t, float>>)>;
		void SetFootprintSink(FootprintSink sink) { m_footprintSink = std::move(sink); }
		// Any thread. Live rows whose textures have not had their first footprint yet: a readback asked for after the row went
		// live has not shown it, and two such readbacks have not passed without it (a row off screen). Readiness waits for them,
		// since until then a streamed texture holds only its bootstrap mip (Materials_Cutover.md D12).
		uint32_t AwaitingFootprintRows() const { return m_awaitingFootprintCount.load(std::memory_order_acquire); }
		// The per-bin pixel counts the classification writes (Materials::Evaluation::PixelCounts), read back for coalescing.
		void SetPixelCountBuffer(std::shared_ptr<DynamicStructuredBuffer<uint32_t>> counts) { m_pixelCounts = std::move(counts); }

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
			uint32_t instanceRow = 0;
			std::vector<uint32_t> materialRows;
			uint32_t commits = 0; // commits it has waited (BR_TEST_PROGRAM_LIVE_DELAY_COMMITS)
		};
		// The proxy program's table entry, made at the first content bind (UINT32_MAX: none, or it does not compile).
		void EnsureProxyProgram();
		void ReleaseRowProxy(uint32_t materialRow);
		// Forward buckets (stages 6 and 6c): acquired, requested, live or released per program and geometry key; BucketFlags kept to
		// the published buckets.
		void CommitForwardBuckets(const RasterBuckets& buckets);
		// The programs the path tracer gives hit groups (BrMaterialPathTraceProgramSet), published when they change.
		void PublishPathTracePrograms();
		void Upload();
		// Gives each instance row the dynamic values of the material row that binds it (the runtime packs the records).
		void GiveDynamicValues();
		void RequestDemandReadback();
		void RequestFootprintReadback();
		// The old-path counters (stage 14a): the last readback taken and logged when it changed, then the next asked for.
		void TakeOldPathCounters();
		// Folds m_oldPath into the peaks; the first non-terrain work is logged at once, not rate limited (stage 14b's gate).
		void NoteOldPathPeak();
		// D13: a displacing row's height textures asked for at once, at bind and when it goes live, rather than after a readback.
		void ReportDisplacementTextures(uint32_t instanceRow, uint32_t programIndex);
		void RequestOldPathReadback();
		// Rows noted with voxel geometry since the last commit: the programs bound to them want their voxel variant.
		void TakeVoxelGeometryRows();
		void WantVoxelVariant(uint32_t programIndex);
		// The last footprints read back as textures' footprints for the sink, then a reset of the words.
		void ReportFootprints();
		// The instance's per-role feedback offsets (FeedbackOffsets), kept for ReportFootprints.
		void SetInstanceFeedback(uint32_t instanceRow, uint32_t programIndex, const slab::mg::Program& program, const slab::mg::Instance& instance);
		// The table entry of the binding's program, its file written once; UINT32_MAX with `error` set on failure.
		uint32_t EnsureProgram(const MaterialProgramBinding& binding, std::string& error);
		// Instance rows are reference counted: a pending binding, a row's target (BindRow) and a row's live binding each hold a use.
		// The last use frees the row (MaterialInstancePool::Remove) and counts down its program's instances.
		uint32_t AddInstance(uint32_t programIndex, const MaterialProgramBinding& binding, const std::vector<std::string>& streams,
			const ::materials::ResolveProgramTexture& resolve);
		uint32_t AddInstance(uint32_t programIndex, const slab::mg::Instance& instance, const ::materials::ResolveProgramTexture& resolve);
		// Coalescing (stage 5d, above). A row's family data: its instance in the family's maximal layout and its textures by
		// family role, resolved at bind.
		struct RowFamily {
			std::vector<uint8_t> block;
			std::vector<slab::mg::RoleBinding> bindings;
			std::vector<::materials::ProgramTextureBinding> textures;
		};
		// The smallest live superset of the program in its family, or UINT32_MAX. `live`: the child is live, so the parent's
		// geometry variants must be live where the child's are.
		uint32_t FindFamilyParent(uint32_t programIndex, bool live) const;
		// The row's instance on `parent`, from its family data; nullopt when the layouts do not nest.
		std::optional<slab::mg::Instance> MakeFamilyInstance(uint32_t parent, const RowFamily& family) const;
		::materials::ResolveProgramTexture FamilyResolve(uint32_t parent, const RowFamily& family) const;
		// Moves a row's live binding to a new instance row of program `program` in its bin.
		void MoveLiveRow(uint32_t materialRow, uint32_t instanceRow, uint32_t program);
		void RequestPixelCountReadback();
		// The last pixel counts read back: per-program pixels, coalescing decisions, and the rows they move.
		void Coalesce();
		void AddInstanceUse(uint32_t instanceRow);
		void ReleaseInstanceUse(uint32_t instanceRow);
		void DropPendingRow(uint32_t materialRow);

		::materials::ProgramRuntime m_runtime;
		std::vector<std::unique_ptr<Program>> m_programs; // by the runtime's program index
		std::vector<PendingBinding> m_pending;
		struct RowInstance { uint32_t program = 0; uint32_t instanceRow = 0; };
		std::unordered_map<uint32_t, RowInstance> m_rowInstances; // content bindings by material row (BindRow): the latest target
		std::unordered_map<uint32_t, uint32_t> m_liveRows;       // material row -> the instance row its binding words name
		std::unordered_map<uint32_t, uint32_t> m_rowProxies;     // material row -> its proxy instance row, while it is bound
		std::unordered_map<uint32_t, RowFamily> m_rowFamilies;   // material row -> its family data (content rows of a family)
		uint32_t m_proxyProgram = UINT32_MAX;
		bool m_proxyTried = false;
		std::unordered_map<uint32_t, ::materials::ProgramRuntime::Values> m_dynamicValues; // per material row
		std::vector<uint32_t> m_bindingWords; // 2 per material row
		std::vector<uint32_t> m_binRecordWords;
		bool m_dirty = false;

		struct Row16 { uint32_t v[4]; };
		// One binding per material row, read as uint4: instance row + 1 (0: none), bin, Reyes bin, voxel bin (~0: none).
		struct BindingEntry { uint32_t instance = 0, bin = 0, reyesBin = UINT32_MAX, voxelBin = UINT32_MAX; };
		// The published group (above), by its families' order here.
		enum StorageFamily : uint32_t {
			kBindings, kRows, kConstants, kSpans, kDynamicOffsets, kDynamic, kInstanceRecords, kDisplacement, kForwardBuckets,
			kRayHitBins, kProxyRows, kStorageFamilyCount
		};
		std::shared_ptr<org::modules::IModulePublicationService> m_publication;
		org::modules::IModulePublicationService::GroupId m_storageGroup = 0;
		std::array<org::modules::IModulePublicationService::FamilyId, kStorageFamilyCount> m_storageFamilies{};
		std::array<std::shared_ptr<org::IResourceResolver>, kStorageFamilyCount> m_storageResolvers;
		uint64_t m_storagePosts = 0;
		std::shared_ptr<DynamicStructuredBuffer<uint32_t>> m_binRecordWordsBuffer;
		std::shared_ptr<DynamicStructuredBuffer<uint32_t>> m_recordBases;
		std::shared_ptr<DynamicStructuredBuffer<uint32_t>> m_recordPool;
		std::shared_ptr<DynamicStructuredBuffer<uint32_t>> m_recordCursor;
		std::shared_ptr<DynamicStructuredBuffer<uint32_t>> m_footprints;
		uint32_t m_footprintWords = 0; // the buffer's words: MATERIALS_FOOTPRINT_BASES per instance row
		std::vector<std::vector<float>> m_instanceFeedbackOffsets; // per instance row, per role
		FootprintSink m_footprintSink;
		struct WordsReadback {
			std::mutex mutex;
			std::vector<uint32_t> words;
			bool fresh = false;
			std::atomic<bool> inFlight{ false };
			uint64_t answeredSequence = 0; // the request the words answer (footprints only)
		};
		std::shared_ptr<WordsReadback> m_footprintReadback;
		uint32_t m_commitsSinceFootprintReadback = 0;
		uint64_t m_footprintRequestSequence = 0;
		// Instance rows waiting for their first footprint (AwaitingFootprintRows): the first request that can show it, and the
		// answers since that did not.
		struct AwaitingFootprint {
			uint64_t firstSequence = 0;
			uint32_t misses = 0;
		};
		std::unordered_map<uint32_t, AwaitingFootprint> m_awaitingFootprint;
		std::atomic<uint32_t> m_awaitingFootprintCount{ 0 };
		std::shared_ptr<DynamicStructuredBuffer<uint32_t>> m_pixelCounts;
		std::shared_ptr<WordsReadback> m_pixelReadback;
		std::shared_ptr<DynamicStructuredBuffer<uint32_t>> m_oldPathCounters;
		std::shared_ptr<WordsReadback> m_oldPathReadback;
		uint32_t m_commitsSinceOldPathReadback = 0;
		uint32_t m_commitsInOldPathWindow = 0;
		br::diagnostics::MaterialOldPathCounts m_oldPath;
		br::diagnostics::MaterialOldPathCounts m_loggedOldPath;
		br::diagnostics::MaterialOldPathCounts m_oldPathPeak;
		bool m_loggedFirstOldPath = false;
		std::chrono::steady_clock::time_point m_lastOldPathLog{};
		uint32_t m_commitsSincePixelReadback = 0;
		std::array<uint32_t, 4> m_loggedPixelKey{}; // the bins-with-pixels summary last logged
		// Per material row: (displacement case, instance row) while its displacement is live (stage 4c2).
		struct DisplacementEntry { uint32_t displacementCase = 0, instanceRow = 0; };
		// Per material row: its forward buckets + 1 for unskinned and skinned geometry, or 0 (stage 6c).
		struct ForwardBucketEntry { uint32_t unskinned = 0, skinned = 0; };
		// A forward entry's bit: the row is held in the bucket, not drawn (clodHostMaterial.hlsli BR_MATERIAL_FORWARD_BUCKET_HELD).
		static constexpr uint32_t kForwardBucketHeld = 0x80000000u;
		uint32_t m_forwardHeldRows = 0;
		bool m_skinnedGeometry = false; // a published bucket has been skinned: programs acquire their skinned forward buckets
		std::vector<uint32_t> m_pathTraceProgramKey;                         // the programs last published for the path tracer
		std::shared_ptr<DynamicStructuredBuffer<uint32_t>> m_bucketFlags;    // per published raster bucket: its flags
		std::vector<uint32_t> m_publishedBucketFlags;                       // the flags m_bucketFlags holds
		uint32_t m_rayHitLiveRows = 0;                                      // rows the last upload lists for the hit classification
		uint32_t m_forwardLiveRows = 0;                                     // rows the last upload moved to a forward bucket
		uint64_t m_activeDisplacementDispatch = 0; // the dispatch the displacing passes ran at the last commit
		uint32_t m_displacementLiveRows = 0;       // rows the last upload marked live
		uint64_t m_loggedDisplacementDispatch = 0; // the dispatch the live-rows log last named

		// The record words the last frame read back asked for, and whether a readback is in flight.
		std::shared_ptr<std::atomic<uint64_t>> m_demand;
		std::shared_ptr<std::atomic<bool>> m_readbackInFlight;
		uint32_t m_commitsSinceReadback = 0;
		bool m_reportedBadDemand = false; // an implausible demand was read back and logged (once)
	};

} // namespace br::render
