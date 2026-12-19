#pragma once

// A compiled material program and its instance data (Materials_Overhaul_Plan.md §4.1 stages 2-5, §5.2, §5.4;
// docs/material/Materials_Compiler.md, the description). The compiler (MaterialCompiler.h) turns a MaterialGraph into:
//
//   - a Program: immutable, shared by every material of the same canonical structure. It holds the canonical graph (the
//     template the reference and, from OP3, the HLSL backend read), the constant layouts per slot class, the binding roles,
//     the slices with their requirement sets, the coverage class, the surface counts and the record size of storage layout 7.
//     Its hash is its identity: canonical structure, static values, node/kind/function/custom/provider versions, the compiler,
//     constant-layout and record-layout versions. Values, texture names and node names are not part of it.
//   - an Instance: the material-constant block (bytes in the program's layout), the slot values at f64 (for the reference),
//     and the binding table (one entry per role: the texture and its sampler state).
//
// Constant blocks follow one packing rule (PackConstantLayout): a slot of n 32-bit components (n <= 4) takes n consecutive
// words inside one 16-byte row, at the first such place in slot order; a matrix takes whole rows (one float4 row per matrix
// row). Blocks are a whole number of rows. Floats are IEEE binary32, integers int32, booleans uint32 0 or 1.

#include <array>
#include <optional>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <vector>

#include "SlabCore/MaterialDerivatives.h"
#include "SlabCore/MaterialGraph.h"
#include "SlabCore/MaterialProviders.h"
#include "SlabCore/SlabFit.h"

namespace slab::mg {

	// Bumped when the compiler's canonical form or identity serialisation changes (every program hash changes with it).
	// 2: OP2 stage 2 (derivative plans, budget fits in the identity, static numerics marked in the canonical graph). 3: D160 (an opaque
	// graph with a specular transmission whose weight is not a literal 0 compiles blended, RenderedAlphaMode).
	inline constexpr uint32_t kMaterialCompilerVersion = 3;
	// Bumped when PackConstantLayout or the block encoding changes.
	inline constexpr uint32_t kConstantLayoutVersion = 1;

	// The 64-bit program identity. Hex() is the content name of generated files (findings item 4: p_<hash>.hlsli).
	struct ProgramHash {
		uint64_t value = 0;
		std::string Hex() const;
		bool operator==(const ProgramHash &) const = default;
		auto operator<=>(const ProgramHash &) const = default;
	};

	// Where a slot's value lives (findings item 5; language reference §1.1).
	enum class ConstantClass : uint8_t {
		MaterialConstant = 0, // the instance's constant block, journaled
		PerFrameDynamic = 1,  // the per-frame dynamic record (material.* values)
		PerInstance = 2,	  // the per-instance material record (instance.* values)
	};
	inline constexpr uint32_t kConstantClassCount = 3;
	const char *ConstantClassName(ConstantClass cls);

	struct ConstantSlot {
		std::string name; // diagnostics: "<node>.<input>" for a material constant, the declaration name for the others
		BaseType type = BaseType::Float;
		uint32_t offset = 0; // bytes, in its class's block
		uint32_t size = 0;	 // bytes
		uint32_t slices = 0; // SliceBits of the slices that read it
		// Material constants: the canonical graph's literals that hold this slot's value (one, or several where a value was
		// substituted into uniform inputs), and the source position it came from (stable across reorderings of one graph).
		std::vector<uint32_t> literals;
		uint64_t source = 0;
	};

	struct ConstantLayout {
		std::vector<ConstantSlot> slots; // in canonical order; offsets from PackConstantLayout (or the family's)
		uint32_t size = 0;				 // bytes, a multiple of 16
	};

	// Packs slots of the given types in order (the rule above). Returns the offsets; size receives the block size.
	std::vector<uint32_t> PackConstantLayout(std::span<const BaseType> types, uint32_t &size);
	// The bytes a slot of `type` occupies (matrices: 16 per row).
	uint32_t ConstantSlotSize(BaseType type);
	// Encodes values (one per slot, in slot order) into a block of layout.size bytes; decodes them back (binary32 precision).
	std::vector<uint8_t> EncodeConstantBlock(const ConstantLayout &layout, std::span<const Value> values);
	std::vector<Value> DecodeConstantBlock(const ConstantLayout &layout, std::span<const uint8_t> block);

	// One literal of the canonical graph that a binding role writes (the file, or one of its sampler strings).
	struct RoleUse {
		uint32_t literal = kInvalid;
		enum class Field : uint8_t { File = 0, UAddressMode, VAddressMode, FilterType } field = Field::File;
	};

	// A binding role: one texture of the instance's binding span (plan §4.1 stage 3). Samples that name the same texture with
	// the same sampler state share a role (canonicalisation merges them), so the pattern of sharing is structure.
	struct BindingRole {
		BaseType type = BaseType::Filename;
		uint32_t slices = 0; // SliceBits
		std::vector<RoleUse> uses;
		uint32_t familyRole = kInvalid; // the family's role index (ProgramFamily), when the program is in a family
	};

	// The instance's entry for a role.
	struct RoleBinding {
		std::string file;
		std::string uaddressmode;
		std::string vaddressmode;
		std::string filtertype;
		bool neutral = false; // a coalescing family's absent texture: the built-in 1x1 texture of neutralTexel
		std::array<double, 4> neutralTexel{};
		bool operator==(const RoleBinding &) const = default;
	};

	// Per-output slices (plan §3.6, §4.1 stage 5). Coverage, Displacement and Surface are the IR's slices (SliceBits); Occlusion
	// and each blend export are outputs read by the shading slice, listed separately so a consumer that wants only one of them
	// (AO, the run-time composition's blend weights) knows what it needs.
	// SurfaceLite is the Surface slice fitted to one closure (plan §4.1 stage 7): it reads what Surface reads; its fit is
	// Program::surfaceLite.
	enum class SliceOutput : uint8_t { Surface = 0, Coverage, Displacement, Occlusion, Blend, SurfaceLite };
	const char *SliceOutputName(SliceOutput output);

	struct ProgramSlice {
		SliceOutput output = SliceOutput::Surface;
		std::string name;						// "surface", "surfacelite", "coverage", "displacement", "occlusion", "blend.<name>"
		bool present = false;					// the output exists (and the slice has something to evaluate)
		RequirementSet requirements;			// what the consumer must fetch for this slice alone
		std::vector<std::string> providers;		// bound provider names, sorted
		std::vector<uint32_t> roles;			// binding roles read
		std::vector<uint32_t> slots;			// material-constant slots read
		std::vector<std::string> dynamicValues; // per-frame dynamic and per-instance names read
		uint32_t nodes = 0;						// canonical nodes in the slice
		uint32_t samples = 0;					// texture sample nodes
	};

	// Coverage classes (plan §5.4, with §16 item 20 and the findings' rule that class 1 takes a UV transform from any slot class).
	enum class CoverageClass : uint8_t {
		Opaque = 0,		  // coverage is 1 (or the alpha mode is opaque)
		Canonical = 1,	  // one texture channel times a uniform factor against a uniform cutoff, at an affine transform of one UV set
		Bakeable = 2,	  // depends only on UV-space material constants and textures: the preprocessor bakes a mask
		Programmable = 3, // anything else (time, positions, normals, vertex colour, per-instance or per-frame values)
	};
	const char *CoverageClassName(CoverageClass cls);

	struct CoverageInfo {
		CoverageClass cls = CoverageClass::Opaque;
		std::string reason; // why it is not a lower class
		// Class 1: the texture, the channel read, the UV set, whether the UV is transformed and whether a factor multiplies it.
		// A class 1 coverage with no texture (role kInvalid) is a uniform coverage value.
		uint32_t role = kInvalid;
		uint32_t channel = 0;
		uint32_t uvSet = 0;
		bool transformed = false;
		bool factor = false;
		// Class 1: the slot classes the transform, factor and cutoff read (bit per ConstantClass).
		uint32_t constantClasses = 0;
	};

	// The surface's shape and storage (Materials_Storage_Layout.md §7, layout 9: 4n + 16 per Slab + 8 per Fuzz + 16 + 16 or 32
	// per registered kind + 4 per extra basis + 16 per extension unit + 4 for the extension table). Counts are of instances: a
	// closure reached through two parents counts twice.
	struct SurfaceShape {
		uint32_t closures = 0;
		uint32_t covers = 0; // closures inside some Layer's top
		uint32_t layers = 0;
		uint32_t mixes = 0;
		uint32_t fieldSurfaces = 0; // surface-valued external values (one closure each)
		uint32_t customSurfaces = 0; // custom surface nodes (their declared closures counted in closures, glints)
		uint32_t glints = 0;
		uint32_t extensions = 0;     // closure extensions, glints included
		uint32_t extensionUnits = 0; // their payloads, in 16-byte units
		bool extensionTable = false; // an extension is not a glint, or a closure carries two: the table word
		uint32_t extraBases = 0;	// distinct closure normals beyond the first
		uint32_t kinds = 0;			// bit per closure kind id (0-31)
		bool maySimple = false;		// one Slab closure, no extension, F90 not connected: storage may keep it in the guide targets
		uint32_t recordBytes = 0;	// a complex pixel's record (0 when the surface is empty)
		bool exceedsRecord = false; // more closures than storage holds (4), more than 3 extra bases or 4 extensions: the fit must reduce it
	};

	// A coalescing family (Materials_Fit.md §9): programs from one library function that differ only in which optional inputs
	// are present. They share one constant layout and one role numbering, the family's maximal program's.
	struct ProgramFamily {
		bool valid = false;
		uint64_t id = 0; // the library function, its version and the maximal program's hash
		std::string function;
		uint32_t version = 0;
		std::vector<std::string> optionalInputs;
		uint32_t presentMask = 0; // bit i: optional input i is present in this program
		ProgramHash maximal;	  // the family's maximal program (every optional input present)
		uint32_t blockSize = 0;	  // the maximal program's material-constant block size
		uint32_t roleCount = 0;	  // the maximal program's role count
	};

	// --- The budget fit (plan §4.1 stage 7, §6.4; Materials_Fit.md; Materials_Storage_Layout.md §7) ----------------------------

	// A quality setting's per-pixel budget (OD5). The presets are a compiler option; their numbers enter program identity, since
	// the plans they give are code the kernel runs.
	struct BudgetPreset {
		std::string name;
		FitBudget budget;
	};
	// OD5: high 4 closures, 2 covers, 96 B; medium 2, 1, 48 B; low (SurfaceLite) 1, 0, 36 B.
	inline std::vector<BudgetPreset> DefaultBudgetPresets() {
		return {{"high", {4, 2, 96}}, {"medium", {2, 1, 48}}, {"low", {1, 0, 36}}};
	}
	// The SurfaceLite slice's budget: one closure, no cover, the low cap.
	inline constexpr FitBudget kSurfaceLiteBudget{1, 0, 36};

	// One preset's plan for the program's surface. Shape-only: the same for every instance of the program.
	struct ProgramFit {
		std::string preset;
		FitBudget budget;
		FitPlan plan;			  // empty when the surface fits; plan.before / plan.after count the fit's shape
		uint32_t recordBytes = 0; // a complex pixel's record after the fit (the surface's own when the plan is empty)
	};

	// An overlay source's declared shape (OD19): the closures and covers its surface can have, typically one slab.
	struct OverlayShape {
		std::string name;
		OverlayOperator op = OverlayOperator::MixOver;
		NormalForm shape; // weights are ignored
	};
	// One (program, overlay source, preset) plan. plan.endpointExact: both run-time endpoints are reproduced exactly.
	struct ProgramOverlayFit {
		std::string source;
		std::string preset;
		OverlayOperator op = OverlayOperator::MixOver;
		FitPlan plan;
	};

	struct CompileStatistics {
		uint32_t sourceNodes = 0; // root body plus every inlined function body
		uint32_t inlinedCalls = 0;
		uint32_t folded = 0;	// nodes replaced by constants, endpoints and pass-throughs
		uint32_t endpoints = 0; // literals made static by the endpoint rule
		uint32_t merged = 0;	// nodes merged by common-subexpression elimination
		uint32_t canonicalNodes = 0;
	};

	struct Program {
		ProgramHash hash;
		MaterialGraph canonical; // the template: slot literals hold zeros, roles empty names; InstantiateProgram fills them
		std::array<ConstantLayout, kConstantClassCount> layouts;
		std::vector<BindingRole> roles;
		std::vector<ProgramSlice> slices; // surface, coverage, displacement, occlusion, then blend exports by name
		CoverageInfo coverage;
		SurfaceShape surface;
		ProgramFamily family;
		// Stage 6: coordinate derivatives (MaterialDerivatives.h), the data the HLSL backend emits.
		DerivativePlan derivatives;
		// Stage 7: the surface as the fit sees it (FlattenStructure of the program, empty-surface stand-ins pruned, normals and
		// glint variants annotated; its weights are those of the compile that made it and mean nothing), the plan per preset,
		// SurfaceLite's and the overlay plans. A surface the reference cannot lower has none (a diagnostic says so).
		NormalForm fitShape;
		bool fitted = false;
		std::vector<ProgramFit> fits;
		ProgramFit surfaceLite;
		std::vector<ProgramOverlayFit> overlayFits;
		AlphaMode alphaMode = AlphaMode::Opaque;
		bool twoSided = false;
		std::vector<std::pair<std::string, uint32_t>> providerVersions; // bound providers: part of the identity
		// The names the canonical graph's link left unbound (sorted): their reads take their defaults, which the canonical graph
		// holds, so the identity implies them. With providerVersions, the program's link: a registry that binds exactly these
		// reproduces the program from its source graph (ProgramSetArchive.h entries).
		std::vector<std::string> unboundProviders;
		// Of the compile that made this object, not identity: another source graph compiling to the same program has its own.
		CompileStatistics statistics;

		const ConstantLayout &Constants(ConstantClass cls = ConstantClass::MaterialConstant) const { return layouts[static_cast<uint32_t>(cls)]; }
		const ProgramSlice *FindSlice(std::string_view name) const;
		const ProgramFit *FindFit(std::string_view preset) const;
	};

	struct Instance {
		ProgramHash program;
		std::vector<Value> values;		   // per material-constant slot, f64 (what the source graph held)
		std::vector<uint8_t> block;		   // the constant block (binary32), in the program's (or family's) layout
		std::vector<RoleBinding> bindings; // per role
		// Family programs: a block and a binding table of the family's maximal layout, with the absent inputs at their neutral
		// values, for running on any coalesced parent (Materials_Fit.md §9). Empty outside a family.
		std::vector<uint8_t> familyBlock;
		std::vector<RoleBinding> familyBindings;
	};

	// Which values InstantiateProgram writes: the f64 values (exact) or the block decoded at binary32 (what the GPU reads).
	enum class InstanceValues : uint8_t { Exact = 0, Block = 1 };

	// The program's canonical graph with the instance's values and bindings in place: what the reference evaluates for "the
	// program with its instance data". Throws std::invalid_argument when the instance does not match the program.
	MaterialGraph InstantiateProgram(const Program &program, const Instance &instance, InstanceValues values = InstanceValues::Exact);

	// A stable, human-readable description (layouts, roles, slices, coverage, shape, family) for tests, tools and reports.
	std::string DescribeProgram(const Program &program);

	// The displacement bound: the largest magnitude the graph's displacement output takes at any
	// sample (a vector's length), from its slice by interval arithmetic over its nodes: literals exact; clamp, mix, add,
	// subtract, multiply, divide, min, max, absval, remap, smoothstep, extract, convert, combine and the conditionals by their
	// ranges; a host value `hostValues` names by the range the host states for it; anything else (a texture's texel, a geometric
	// or provider value, a custom node, a fold) unbounded. nullopt when the graph has no displacement output or its range is
	// unbounded (an unclamped texel). OpenPBR's and the terrain's displacement, mix(displacement_min, displacement_max,
	// clamp(h, 0, 1)) times a host scale s, bound at max(abs(min), abs(max)) s.
	//
	// HostValueRanges: what a host knows of its own named values (br_external declarations, e.g. a renderer's displacement scale):
	// the range each takes over every sample, per component.
	struct HostValueRange {
		double low = 0.0;
		double high = 0.0;
		bool operator==(const HostValueRange &) const = default;
	};
	using HostValueRanges = std::map<std::string, HostValueRange, std::less<>>;
	std::optional<double> DisplacementBound(const MaterialGraph &graph, const HostValueRanges &hostValues = {});
	// A program instance's: its canonical graph with the instance's values as the GPU reads them (InstanceValues::Block).
	std::optional<double> DisplacementBound(const Program &program, const Instance &instance, const HostValueRanges &hostValues = {});

} // namespace slab::mg
