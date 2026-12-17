#pragma once

// The f64 reference interpreter of the material language (plan §3, §17; docs/material/Materials_Graph_IR.md §7): every
// primitive with MaterialX semantics and the numeric rules of Materials_Language_Reference.md §2.3, external values from
// a link (MaterialProviders.h) and a sample fixture, image samples from a texel fixture, closures through the kinds' CPU
// models, and surfaces through the normal form (SlabNormalForm.h; Mix in Parameter mode by the fit's merge rule,
// SlabFit.h MergeClosures).
//
// Precision: node rules (inline expressions) run at f64. Imported MaterialX function bodies (noise, hsv, flake, the
// compositing files, pbrlib's helpers) run as float32 twins, as language reference §2.2 rule 4 asks; they are hand ports
// until OP3's MaterialsNodeImport generates them. Golden values against MaterialX's own renderer plug in at
// MaterialReferenceTests' golden table (open: OP3, with WARP).

#include <array>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "SlabCore/MaterialGraph.h"
#include "SlabCore/MaterialProviders.h"
#include "SlabCore/SlabGraph.h"
#include "SlabCore/SlabKinds.h"
#include "SlabCore/SlabNormalForm.h"
#include "SlabCore/SlabReference.h"

namespace slab {
	struct SlabTables;
}

namespace slab::mg {

	// An image sample the reference asks the fixture for. uv is in D3D space (v down): MaterialX's (u, v) read at (u, 1 - v)
	// (language reference §1.2), after the node's address modes.
	struct TextureQuery {
		std::string file;
		ColorSpace colorSpace = kWorkingColorSpace; // the node's: the reference decodes what the fixture returns
		std::array<double, 2> uv{};
		std::string node; // the image node's name
		// The handle's type (W103): Filename for image's 2D sample (uv); for br_image2darray TextureArray (uv, and layer as the node
		// gives it, before rounding); for br_image3d Texture3D (coord: u, 1 - v, w); for br_imagecube TextureCube (coord: the
		// direction as given).
		BaseType handle = BaseType::Filename;
		std::array<double, 3> coord{};
		int32_t layer = 0;
	};
	// The stored texel (encoded, as the file holds it), or nullopt: the image node's default.
	using TexelFixture = std::function<std::optional<std::array<double, 4>>(const TextureQuery& query)>;

	// One call of a custom node's per-sample CPU twin (Materials_Cutover.md stage 4a).
	struct CustomNodeCall {
		const CustomNodeDef& def;
		std::string_view node;         // the node's name
		std::span<const Value> inputs; // evaluated, in definition order; a texture handle (filename input) is its file name
		// The inputs' screen gradients, when the caller has them; empty in the reference, which carries no gradients. A twin that
		// needs a gradient then takes it as zero (the finest footprint).
		std::span<const std::array<Value, 2>> gradients;
		const SampleInputs& sample;
		const TexelFixture& texels; // a texture handle's texels, queried as an image node queries them (uv in D3D space)
	};
	// Returns the node's outputs in definition order, or nullopt (the reference reports it and uses zeros).
	using CustomNodeTwin = std::function<std::optional<std::vector<Value>>(const CustomNodeCall& call)>;

	struct ReferenceInputs {
		SampleInputs sample; // external values by declaration name; texcoords in MaterialX space (the provider's flip done)
		TexelFixture texels;
		// Custom node CPU twins, by node name, else by definition name: evaluated per sample from the node's inputs. They take
		// precedence over customOutputs.
		std::map<std::string, CustomNodeTwin, std::less<>> customTwins;
		// Custom node outputs, by node name, else by definition name: constant twins.
		std::map<std::string, std::vector<Value>, std::less<>> customOutputs;
		// A surface-valued external value (a field surface) as one closure.
		std::map<std::string, SlabParameters, std::less<>> fieldSurfaces;
		// A custom surface node's closure (OP7.2), by node name, else by definition name: a constant twin. Without one the node is
		// a default Slab (SlabParameters{}): its declared shape is what the fit needs, and a CPU twin is optional (LS2 open).
		std::map<std::string, SlabParameters, std::less<>> customSurfaces;
		// Tests only: evaluate a graph that chains parameter mixes (a parameter fold unrolled by hand, MaterialFold.h). Validation
		// refuses the chain (ParameterStructure) because generated code merges one pair at a time; the reference merges it exactly
		// as the fold's loop does, and this drops that refusal from the material's diagnostics instead of returning a proxy.
		bool chainedParameterMixes = false;
	};

	// A closure as the reference built it, in lowering order (the order of the lowered graph's slabs).
	struct ReferenceClosure {
		std::string node; // the closure node's name
		SlabParameters parameters;
		Vec3 normal{ 0.0, 0.0, 1.0 }; // world; the normal form is evaluated in one frame, so this is recorded, not applied
		bool glint = false;
		double glintDensity = 0.0;
		double glintMicroRoughness = 0.0;
		double glintFilterWidth = 0.0;
		// The registered extensions its extension nodes applied (OP8.1), inner first, each with its model's payload
		// (ExtensionKindModel::PayloadOf of Encode of the node's parameters) and strength 1; `closure` is unused here. The glint
		// is not among them (the fields above).
		std::vector<SurfaceExtension> extensions;
	};

	struct ReferenceMaterial {
		SlabGraph lowered;  // the surface as a constant SlabGraph (weights shared where the graph shares their values)
		NormalForm form;    // FlattenSurface(lowered)
		std::vector<ReferenceClosure> closures;
		double coverage = 1.0; // the coverage output, or the root coverage of the surface
		CoverageStatistics rootStatistics;
		AlphaMode alphaMode = AlphaMode::Opaque;
		double alphaCutoff = 0.5;
		bool twoSided = false;
		std::optional<Value> displacement;
		double occlusion = 1.0;
		std::vector<std::pair<std::string, Value>> blend;
		std::vector<std::string> markers; // declarations shown by their marker
		bool proxy = false;               // the link or the reference put the material on its proxy
		std::vector<Diagnostic> diagnostics;
	};

	class MaterialReference {
	public:
		// tables: needed by Mix in Parameter mode (the fit's merge); null makes such mixes exact, with an error diagnostic.
		MaterialReference(const MaterialGraph& graph, const LinkResult& link, ReferenceInputs inputs, const SlabTables* tables = nullptr);
		~MaterialReference();
		MaterialReference(const MaterialReference&) = delete;
		MaterialReference& operator=(const MaterialReference&) = delete;

		// A root-body port's value in a slice (Surface by default). Surface values are not returned here (EvaluateMaterial).
		Value Evaluate(Port port, Slice slice = Slice::Surface);
		// The same inside a fold's loop (OP9.3): the canonical graph's br_fold_index node `foldIndex` reads `element` (the gradient
		// evaluator's per-element values).
		Value EvaluateInFold(Port port, Slice slice, NodeId foldIndex, int32_t element);
		ReferenceMaterial EvaluateMaterial();
		const std::vector<Diagnostic>& Diagnostics() const;

	private:
		struct Impl;
		Impl* m_impl;
	};

	// One value node on literal inputs (in definition order), for tests: the reference's semantics without a graph. Geometric
	// and texture nodes need a graph; transforms read `sample` for their matrices. nullopt and `error` for a node it does not
	// evaluate.
	std::optional<std::vector<Value>> EvaluateValueNode(NodeDefId def, std::span<const Value> inputs, const SampleInputs* sample, std::string& error);

	// The numeric rules of language reference §2.3, for tests and for the compiler's constant folding (OP2).
	namespace rules {
		double Divide(double a, double b);
		double Sqrt(double x);
		double Power(double x, double y);
		double Ln(double x);
		double Modulo(double a, double b);
		double Clamp(double x, double low, double high);
		double Smoothstep(double x, double low, double high);
		double Remap(double x, double inLow, double inHigh, double outLow, double outHigh);
		double Asin(double x);
		double Acos(double x);
		double Atan2(double y, double x);
		double Round(double x);
		int32_t ToInteger(double x);
	} // namespace rules

} // namespace slab::mg
