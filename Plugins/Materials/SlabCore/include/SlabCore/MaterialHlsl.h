#pragma once

// The HLSL backend (Materials_Overhaul_Plan.md §4.1 stage 8, §4.2, §5.1; docs/material/Materials_Codegen.md, the description).
// It turns a compiled Program (MaterialProgram.h) into one generated HLSL file: a namespace per program with one function per
// slice (surface, surfacelite, coverage, displacement, occlusion, blend exports), the program's metadata as compile-time
// constants, and the in-register normal form the surface slice fills (MaterialsShaders/include/materialProgram.hlsli).
//
// The output is a pure function of the program's identity and kHlslGeneratorVersion: the same program gives the same bytes
// in the preprocessor and the renderer (OP0 findings item 4). The file is named by a key that hashes both
// (p_<key>.hlsli), so a generator change names new files and never rewrites one.
//
// The code reads:
//   - material constants from the instance's constant block (row.constantOffset; the program's material-constant layout);
//   - per-frame and per-instance values from the host's dynamic records (the program's other two layouts);
//   - textures through the instance's binding span, one entry per binding role (row.spanOffset + role);
//   - external values through the host's input accessor (MaterialsHostInput), keyed by a hash of the declaration's name and
//     the program's input slot; geometry streams too (the host answers per mesh, false where the mesh has none);
//   - resource views through the generated accessor (materialProviderView.hlsli) and function providers through their HLSL;
//   - imported MaterialX functions from MaterialsShaders/include/mxStdlib.hlsli, called by name;
//   - custom nodes' HLSL from the file their definition names (a registered prefix).
// Gradients follow the program's derivative plan: duals only on its dual nodes, SampleGrad at samples, three-point evaluation
// for rule Finite and for analytic primitives without an HLSL hand rule.
//
// Renderer-free: SlabCore. Writing files is the module's (Materials/MaterialProgramSources.h).

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "SlabCore/MaterialFeedback.h"
#include "SlabCore/MaterialGraph.h"
#include "SlabCore/MaterialProgram.h"
#include "SlabCore/MaterialProviders.h"
#include "SlabCore/SlabFit.h"

namespace slab::mg {

	// Bumped when the generated code changes for the same program (enters every file's key).
	// 1: OP3 stage 2. 2: OP4 stage 1 (fit and overlay plans, merge targets, form capacity macros). 3: OP5 stage 2 (derived F90,
	// sRGB views). 4: OP5 stage 2 (no material name in the file's header, so materials sharing a program write the same bytes).
	// 5: OP5 stage 3c (kClosureRecordComponents; the kernel encodes registered kinds' records). 6: OP5 stage 3d (a dynamic slot's
	// read passes the slot's byte offset, so the host can tell set slots from unset ones). 7: OP5 stage 3e (FeedbackFootprint and
	// kFeedbackBaseCount: footprint feedback per coordinate base). 8: OP5 stage 4b (a passthrough custom node receives its
	// derivative input as a dual: the value, then its two screen gradients). 9: OP5 stage 4d (lazy conditionals: a conditional
	// one of whose sides alone reads a texture or a custom node is a branch, and the unselected side is not evaluated). 10: OP5
	// stage 5d (fused branches: lazy conditionals in one block with the same condition share one branch). 11: OP5 stage 4g (a
	// closure's glint_texcoord: MaterialsClosure.glintUv, glintGrad and MATERIALS_CLOSURE_GLINT_COORD). 12: OP7.6 (no overlay
	// plan tables or sink defines: overlays compose after evaluation, in the compose pass). 13: OP8.1b (extension nodes:
	// MaterialsClosure.extensions and extensionParameters, <ns>_EXTENSIONS and kClosureExtensionComponents; record inputs past
	// four floats in record1). 14: OP8.3 (no stream presence bits: the host answers a stream per mesh; function providers call
	// their own HLSL, resource views the generated accessor, materialProviderView.hlsli). 15: OP8.4 (a provider read that takes its
	// default notes it, MATERIALS_PROGRAM_NOTE_DEFAULT, for the provider defaults debug view; a marker declaration always). 16:
	// OP9.3 (folds: a fold is a [loop] over its list, materialFold.hlsli; a record list is opened once per function and
	// coordinate and before a fold's loop). 18: CS1 (coverage statistics read the kind-aware leaf transmittance,
	// MaterialsKindLeafTransmittance); 17 is skipped: an uncommitted build of 2026-12-16 wrote generator 17 files
	// with other bytes, and a generated file is never rewritten. 19: OP10.4 (an extension's parameters are two float4 per slot,
	// MATERIALS_EXTENSION_PARAMETER_VECTORS, whatever its stored size: eight floats for a one-unit kind, the interior's). 20: D193
	// (b) (runtime gates, HlslGate: a Weight node's closures and an extension absent at zero weight are evaluated inside a branch
	// on the material constants that zero their weight).
	inline constexpr uint32_t kHlslGeneratorVersion = 20;

	// Where an input comes from (MATERIALS_INPUT_* in materialProgram.hlsli).
	enum class HlslInputSource : uint8_t {
		Host = 0,	// a host value by name (geometric values, time, frame, named host providers)
		Stream = 1, // a geometry stream: the host answers per mesh, false where the sample's mesh has none (OP8.3)
		View = 2,	// reserved: resource views read through the generated accessor (materialProviderView.hlsli), never the host
	};

	// One external value the program reads through MaterialsHostInput (its `slot` argument indexes this list).
	struct HlslInput {
		std::string name;
		HlslInputSource source = HlslInputSource::Host;
		uint32_t id = 0;			// FNV-1a 32 of the name: the host's switch key
		BaseType type = BaseType::Invalid;
		bool gradient = false; // a seed: the program reads its gradients
		bool implicit = false; // read by a rule (a space transform's frame, a closure normal's fallback), not a declaration
	};

	// One space matrix the program reads through MaterialsHostSpaceMatrix ("matrix.object_to_world", "matrix.model_to_world").
	struct HlslMatrixInput {
		std::string name;
		uint32_t id = 0;
	};

	// One texture sample the generated code takes (MaterialsHostSampleRole's sampleId).
	struct HlslSample {
		NodeId node = kInvalid; // the canonical image node
		uint32_t role = kInvalid;
		bool gradients = false; // its coordinate carries a dual (else SampleGrad with zero gradients)
		// A texture handle from data (OP9.2, LS3): the handle is a record list's field, not a binding role (role is kInvalid). The
		// host samples it with NonUniformResourceIndex and reports streaming demand per texture (MATERIALS_ROLE_DATA).
		bool data = false;
	};

	// A record list the program reads (OP9.2): its provider, its schema as laid out, and where its resources are named.
	struct HlslList {
		std::string provider;
		std::vector<RecordField> record;
		uint32_t stride = 0; // rows
		std::string exportName;
		std::string stateResource;
		ViewAddressing addressing = ViewAddressing::WorldPlanar;
	};

	// A Parameter-mode Mix of two Slab or Fuzz closures: the merge (SlabFit.h MergeClosures, which needs the slab tables) is the
	// kernel's Fit step (OP4). The surface slice records the source closure and the weight; the target closure keeps its own
	// parameters until then. Other kinds blend their inputs in the generated code.
	struct HlslMerge {
		uint32_t target = 0; // closure slot
		uint32_t source = 0; // index into the surface's mergeSources
		std::string label;	 // the canonical closure nodes, "c<a>|c<b>"
	};

	struct HlslPathStep {
		uint32_t split = 0;
		uint8_t side = 0;
	};

	// One closure slot of the in-register normal form.
	struct HlslClosureSlot {
		std::string label; // "c<canonical node>" (a field surface: "f<node>"; a merged pair: "c<a>|c<b>")
		NodeId node = kInvalid;
		ClosureKind kind = ClosureKind::Slab;
		bool field = false; // a field surface's closure (the host supplies it)
		uint32_t recordComponents = 0; // a registered kind's record inputs, in floats (the count its EncodeRecord takes)
		// Its registered extensions (extension nodes; the glint is a closure input) in storage order after the glint, and each one's
		// parameters in floats (the count its Encode takes).
		std::vector<ExtensionKind> extensions;
		std::vector<uint32_t> extensionComponents;
		std::vector<bool> extensionGated; // per extension: behind a runtime gate (HlslGate; D193 (b))
		std::vector<HlslPathStep> path;
	};

	// The static part of the program's normal form: what the surface slice's struct holds and how it is shaped. Weights,
	// crossings and parameters are per sample (in the struct); kinds, splits and paths are here and in the file's constants.
	struct HlslSurfaceLayout {
		std::vector<HlslClosureSlot> closures;
		std::vector<SplitKind> splits;
		std::vector<HlslMerge> merges;
		uint32_t selects = 0; // splits added to choose between a field surface and its default (weights 0 or 1)
	};

	// One overlay plan the kernel may run (Program::overlayFits, with the preset as an index into GeneratedProgram::fitPresets).
	struct HlslOverlayPlan {
		std::string source;
		OverlayOperator op = OverlayOperator::MixOver;
		uint32_t preset = 0;
		FitPlan plan;
	};

	// A runtime gate (D193 (b)): the generated surface evaluates a layer (a Weight node's closures, or an extension that is absent
	// at zero weight, ExtensionKindModel::AbsentAtZeroWeight) inside `[branch] if` on material constants, any of which at zero makes
	// the layer's weight zero: a closed gate leaves its closures at weight 0 (the form prunes them, as it prunes any zero-weight
	// closure) and its extension off. The condition reads only the instance's constant block, so it is uniform per instance: a
	// host batches instances by the gates they close (ClosedGateMask) so that one dispatch never mixes code paths.
	struct HlslGate {
		std::vector<uint32_t> offsets; // the float slots (bytes, in the material constant block) that must all be non-zero to open it
		std::string label;			   // the gated node's name, for reports
	};

	struct HlslOptions {
		// Ignored for now; reserved for debug taps (findings item 14).
		bool debugTaps = false;
	};

	struct GeneratedProgram {
		bool ok = false;
		ProgramHash program;
		uint64_t key = 0;		 // the file's content key: program hash and generator version
		std::string fileName;	 // p_<key>.hlsli
		std::string includePath; // MaterialsPrograms/p_<key>.hlsli
		std::string ns;			 // mp_<key>: the namespace the file declares
		std::string source;
		std::vector<HlslInput> inputs;
		std::vector<HlslMatrixInput> matrices;
		std::vector<std::string> streams; // geometry streams the program reads, sorted (the host's missing-stream report checks them)
		// Whether a read can take its declaration's default and notes it (MATERIALS_PROGRAM_NOTE_DEFAULT, the provider defaults
		// debug view, materialDebug.hlsli): a provider's read (function, view, stream) or a marker declaration with no provider.
		bool notesDefaults = false;
		std::vector<HlslSample> samples;
		std::vector<HlslList> lists; // record lists read (OP9.2), in first-read order
		FeedbackPlan feedback; // footprint feedback: the bases FeedbackFootprint reports and each role's base and offset
		HlslSurfaceLayout surface;
		// The fit plans the file holds (kFitOps): one per preset in Program::fits order, then SurfaceLite's; none when the
		// program is not fitted. fitReplanned: the generated form is not Program::fitShape, so the presets were planned again on
		// it (and the overlay plans dropped); a warning says so.
		std::vector<std::string> fitPresets;
		std::vector<FitPlan> fitPlans;
		std::vector<HlslOverlayPlan> overlayPlans;
		bool fitReplanned = false;
		uint32_t formSinks = 0;	   // the most Sink ops of one fit plan: the kernel's extra form nodes
		uint32_t overlaySinks = 0; // the same over the overlay plans
		std::vector<std::string> blends; // blend export names, in EvaluateBlend's index order
		std::vector<BaseType> blendTypes;
		// Requirement masks (RequirementBits) per function: surface, coverage, displacement, occlusion; the union.
		uint32_t requirementsSurface = 0;
		uint32_t requirementsCoverage = 0;
		uint32_t requirementsDisplacement = 0;
		uint32_t requirementsOcclusion = 0;
		uint32_t requirements = 0;
		// What the displacement stage reads (docs/material/Materials_Cutover.md stage 4c), from the program's displacement slice, so
		// a host can find the texture and UV set behind EvaluateDisplacement without the source: the binding roles it samples
		// (Program::roles), the host values it reads (bound provider names: "uv<N>" for a UV set, positions, normals, named host
		// values), the one UV set N it reads, kInvalid when it reads none or several, and how many it reads. Empty without a
		// displacement output.
		std::vector<uint32_t> displacementRoles;
		std::vector<std::string> displacementInputs;
		uint32_t displacementUvSet = kInvalid;
		uint32_t displacementUvSets = 0;
		// The displacement slice's key (OP6.4): a hash of EvaluateDisplacement's text, 0 without a displacement output. The text
		// names no symbol of the program's namespace, so programs with equal keys displace alike (one displacement case).
		uint64_t displacementKey = 0;
		std::vector<std::string> includes; // custom nodes' and function providers' files, in include order
		// What the program's bound providers read beyond the program host (ProviderRegistration::resources: resource set names a
		// host declares on the passes that run the program; OP8.2), sorted and unique. Not part of the file or its key.
		std::vector<std::string> resources;
		// Whether the surface can transmit (OP10.4-OP10.9): some closure slot carries an Interior extension (diffuse or specular
		// transmission, subsurface, a volume), is of a kind other than Slab that transmits (ClosureKindModel::Transmits; Slab
		// transmits only through its Interior extensions), or is a field surface's (the host's closure, unknown here). A host
		// compiles the transmission lobe only for programs that transmit (BasicRenderer: the path tracer's closest hit,
		// pathTrace.lib.hlsl PATH_TRACE_PROGRAM_TRANSMITS; Materials_Cutover.md D136). Not part of the file or its key.
		bool transmits = false;
		// The surface slice's runtime gates (HlslGate), bit i of ClosedGateMask for gate i. Not part of the file's key (the file
		// holds their conditions).
		std::vector<HlslGate> gates;
		std::vector<Diagnostic> diagnostics;
	};

	// Whether the backend emits runtime gates (HlslGate; on by default). Process-wide, read as each program is generated; off, a
	// program's file key differs from the gated file's (a test switch: BasicRenderer's BR_TEST_NO_RUNTIME_GATES=1, D193 (b)).
	void SetRuntimeGates(bool enabled);
	bool RuntimeGates();

	// The gates of `program` (GeneratedProgram::gates, the first 32) an instance's constant block closes: bit i set when one of
	// gate i's slots is zero, so the generated code skips that layer. 0: every gate open (or none).
	uint32_t ClosedGateMask(const GeneratedProgram &program, std::span<const uint8_t> block);

	// The content key of a program's generated file.
	uint64_t ProgramSourceKey(const ProgramHash &program);
	// "MaterialsPrograms/" and "p_<key>.hlsli".
	inline constexpr const char *kProgramsIncludePrefix = "MaterialsPrograms/";
	std::string ProgramSourceFileName(const ProgramHash &program);
	// The generator version a program file names in its first line (GenerateProgramHlsl's header); nullopt for text that does not
	// start with that header (a dispatch, another generator's file). A file naming another version than kHlslGeneratorVersion was
	// written by another build: its name hashes the version (ProgramSourceKey), so this build never names it.
	std::optional<uint32_t> ProgramSourceGeneratorVersion(std::string_view text);

	// FNV-1a 32 of an input name: the id MaterialsHostInput switches on.
	uint32_t HlslInputId(std::string_view name);
	// The materials module's include/materialInputIds.hlsli: MATERIALS_PROGRAM_INPUT_* and MATERIALS_PROGRAM_MATRIX_* for the
	// geometric inputs and space matrices a host binds, so hosts include the ids instead of copying them.
	std::string GenerateInputIdsHlsl();

	// Generates the program's HLSL. The registry is the one the program was compiled against (the link is part of the program's
	// identity, so the same registry state gives the same output). ok is false, with an error diagnostic, for a construct the
	// backend does not emit; the file is then not usable.
	GeneratedProgram GenerateProgramHlsl(const Program &program, const ProviderRegistry &registry, const HlslOptions &options = {});

} // namespace slab::mg
