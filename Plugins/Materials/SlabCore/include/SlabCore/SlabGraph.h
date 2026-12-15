#pragma once

// The authored slab material graph (docs/material/Slab_Implementation_Plan.md §4.2): a typed value graph that computes
// per-sample inputs, and a surface graph of slabs composed by Mix, Weight and Layer (Slab_Technical_Guide.md §3).
//
// Both graphs are stored in topological order: every argument or child id is smaller than the id that refers to it. The
// builder guarantees that, and validation rejects a graph that breaks it, so neither graph can contain a cycle.
//
// Units (plan §4.4): linear RGB; perceptual roughness; distances in meters.

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "SlabCore/SlabKindIds.h"

namespace slab {

	using ValueId = uint32_t;
	using NodeId = uint32_t;
	inline constexpr uint32_t kInvalidId = 0xffffffffu;

	enum class ColorSpace : uint8_t {
		Linear = 0,
		Srgb = 1,
	};

	// What a texture's texels mean, which decides how it is filtered and decoded on the GPU.
	enum class TextureUsage : uint8_t {
		Color = 0,
		Scalar = 1,
		Normal = 2,
	};

	// KHR_texture_transform semantics: uv' = T(offset) * R(rotation) * S(scale) * uv.
	struct UvTransform {
		double offset[2] = { 0.0, 0.0 };
		double scale[2] = { 1.0, 1.0 };
		double rotation = 0.0;
		bool IsIdentity() const { return offset[0] == 0.0 && offset[1] == 0.0 && scale[0] == 1.0 && scale[1] == 1.0 && rotation == 0.0; }
	};

	// A texture the graph samples. sourcePath and hostHandle identify it; they are instance data, not topology.
	struct TextureBinding {
		std::string sourcePath;
		uint64_t hostHandle = 0;
		ColorSpace colorSpace = ColorSpace::Linear;
		TextureUsage usage = TextureUsage::Color;
	};

	enum class ValueOp : uint8_t {
		Constant = 0,
		Texture = 1,  // channels of one texture sample
		Multiply = 2, // a * b
		Add = 3,      // a + b
		Lerp = 4,     // a + (b - a) * t, args { a, b, t }
		OneMinus = 5, // 1 - a
		Clamp01 = 6,  // saturate(a)
		Divide = 7,   // a / b, 0 where b is 0
		Sqrt = 8,     // sqrt(max(a, 0))
		Pow = 9,      // max(a, 0)^b, b a scalar
	};

	// One value node, 1 to 4 components. A 1-component argument broadcasts against a wider one.
	struct ValueNode {
		ValueOp op = ValueOp::Constant;
		uint8_t components = 1;
		std::array<double, 4> constant = { 0.0, 0.0, 0.0, 0.0 };
		// Texture: which binding, which channels feed components 0..n-1, and how it is addressed.
		uint32_t texture = kInvalidId;
		std::array<uint8_t, 4> channels = { 0, 1, 2, 3 };
		uint32_t uvSet = 0;
		UvTransform uvTransform;
		std::array<ValueId, 3> args = { kInvalidId, kInvalidId, kInvalidId };
	};

	enum class NormalSpace : uint8_t {
		Tangent = 0,
		Object = 1,
	};

	// A slab's shading normal. Without a map it is the interpolated geometric shading normal.
	struct NormalInput {
		uint32_t texture = kInvalidId;
		std::array<uint8_t, 3> channels = { 0, 1, 2 };
		bool reconstructZ = false; // two-channel map; z = sqrt(1 - x^2 - y^2)
		bool invertGreen = false;  // OpenGL-convention map
		bool negate = false;
		double scale = 1.0;
		uint32_t uvSet = 0;
		UvTransform uvTransform;
		NormalSpace space = NormalSpace::Tangent;
		bool HasMap() const { return texture != kInvalidId; }
	};

	// One slab's interface (Slab_Technical_Guide.md §2.2). Each field is a ValueId in the owning graph.
	struct SlabDesc {
		// The slab's closure kind (SlabKinds.h). Slab: the slab BSDF, every input below. Fuzz (P5b.1): a fuzz layer, the
		// fibres' sheen over what lies beneath: diffuseAlbedo is the fuzz colour and roughness the fuzz roughness, the other
		// inputs are unused, and it has no medium. A fuzz slab lies only on a Layer's top (W?(fuzz)), whose cover it is.
		// A registered kind (id 16 and up, P5b.5) is derived from this slab's inputs as the Slab kind reads them and its own
		// record (16 or 32 bytes, ClosureKindModel::RecordWords), constant per material (ClosureKindModel::FromBase,
		// EncodeRecord); structurally it is an opaque slab.
		ClosureKind kind = ClosureKind::Slab;
		KindWords kindRecord{}; // a registered kind's record; zero for built-in kinds
		ValueId diffuseAlbedo = kInvalidId;    // 3 (or broadcast 1)
		ValueId f0 = kInvalidId;               // 3, normal-incidence reflectance
		ValueId f90 = kInvalidId;              // 3, grazing reflectance
		ValueId roughness = kInvalidId;        // 1, perceptual
		ValueId diffuseRoughness = kInvalidId; // 1, EON sigma
		ValueId emission = kInvalidId;         // 3, emitted radiance
		// The slab's medium (Slab_Technical_Guide.md §2.4), absorbing and non-scattering: its uncollided transmittance at
		// normal incidence through mediumDistance meters. Unset: the medium is opaque, so the slab hides what lies below
		// it and shades with its diffuse lobe. Set: light crosses the medium (a coat, a varnish, tinted glass), and the
		// slab has no diffuse lobe, only its interface. A Layer's thickness is the distance its top's media are crossed.
		ValueId mediumTransmittance = kInvalidId; // 3 (or broadcast 1), in [0, 1]
		ValueId mediumDistance = kInvalidId;      // 1, meters, > 0
		NormalInput normal;

		bool HasMedium() const { return mediumTransmittance != kInvalidId; }
		// Every value input, unset ones as kInvalidId, for passes that visit them all.
		std::array<ValueId, 8> Inputs() const {
			return { diffuseAlbedo, f0, f90, roughness, diffuseRoughness, emission, mediumTransmittance, mediumDistance };
		}
		std::array<ValueId*, 8> MutableInputs() {
			return { &diffuseAlbedo, &f0, &f90, &roughness, &diffuseRoughness, &emission, &mediumTransmittance, &mediumDistance };
		}
	};

	enum class NodeKind : uint8_t {
		Slab = 0,
		Mix = 1,    // (1 - weight) * a + weight * b
		Weight = 2, // coverage weight of a
		Layer = 3,  // a over b, with thickness in meters
	};

	struct SurfaceNode {
		NodeKind kind = NodeKind::Slab;
		uint32_t slab = kInvalidId;
		NodeId a = kInvalidId;
		NodeId b = kInvalidId;
		ValueId weight = kInvalidId;
		ValueId thickness = kInvalidId;
		std::string sourceLabel; // where the node came from, for diagnostics
	};

	enum class AlphaMode : uint8_t {
		Opaque = 0,
		Mask = 1,  // binary coverage test against alphaCutoff before visibility is committed
		Blend = 2, // forward / order-independent transparency
	};

	// What visibility needs from the material: the coverage test and sidedness. Coverage itself is the root Weight.
	struct VisibilityPolicy {
		AlphaMode alphaMode = AlphaMode::Opaque;
		double alphaCutoff = 0.5;
		bool twoSided = false;
	};

	struct SlabGraph {
		std::vector<ValueNode> values;
		std::vector<TextureBinding> textures;
		std::vector<SlabDesc> slabs;
		std::vector<SurfaceNode> nodes;
		NodeId root = kInvalidId;
		VisibilityPolicy visibility;
		// Surface attributes that are not optics: lighting occlusion. kInvalidId when absent.
		ValueId ambientOcclusion = kInvalidId;
		uint64_t sourceIdentity = 0;
		std::string sourceName;
	};

	// Appends nodes in topological order. An operation whose arguments are all constants folds to a constant. Nothing
	// else simplifies by value: x * 1 stays a multiply, because the 1 is instance data an edit may change, and the
	// program must not depend on it. Pruning exact endpoints is a compiler decision (plan P2.5), made explicitly.
	class SlabGraphBuilder {
	public:
		uint32_t AddTexture(TextureBinding binding);

		ValueId Constant(double v);
		ValueId Constant(double r, double g, double b);
		// channelCount channels of the texture, starting from channels[0].
		ValueId Texture(uint32_t texture, uint8_t channelCount, std::array<uint8_t, 4> channels = { 0, 1, 2, 3 }, uint32_t uvSet = 0,
			UvTransform uvTransform = {});
		ValueId Multiply(ValueId a, ValueId b);
		ValueId Add(ValueId a, ValueId b);
		ValueId Lerp(ValueId a, ValueId b, ValueId t);
		ValueId OneMinus(ValueId a);
		ValueId Clamp01(ValueId a);
		ValueId Divide(ValueId a, ValueId b);
		ValueId Sqrt(ValueId a);
		ValueId Pow(ValueId a, ValueId exponent);

		// A slab whose unspecified inputs are the defaults: albedo 0.8, F0 0.04, F90 1, roughness 0.5, diffuse roughness
		// 0, no emission, geometric normal.
		SlabDesc DefaultSlabDesc();
		NodeId Slab(const SlabDesc& desc, std::string sourceLabel = {});
		NodeId Mix(NodeId a, NodeId b, ValueId weight, std::string sourceLabel = {});
		NodeId Weight(NodeId a, ValueId weight, std::string sourceLabel = {});
		NodeId Layer(NodeId top, NodeId bottom, ValueId thicknessMeters, std::string sourceLabel = {});

		void SetRoot(NodeId root) { m_graph.root = root; }
		void SetVisibility(VisibilityPolicy visibility) { m_graph.visibility = visibility; }
		void SetAmbientOcclusion(ValueId value) { m_graph.ambientOcclusion = value; }
		void SetSource(uint64_t identity, std::string name);

		const SlabGraph& Graph() const { return m_graph; }
		// The finished graph, without values nothing references. Ids returned earlier refer to the builder, not to it.
		SlabGraph Build();

		// True when the value is a constant whose components all equal v.
		bool IsConstant(ValueId id, double v) const;
		bool IsConstant(ValueId id) const;

	private:
		ValueId Push(ValueNode node);
		// Appends op(a, b, t), folded to a constant when every argument it reads is one.
		ValueId Op(ValueOp op, ValueId a, ValueId b = kInvalidId, ValueId t = kInvalidId);
		uint8_t BroadcastComponents(ValueId a, ValueId b) const;

		SlabGraph m_graph;
	};

	// Instance edit: replaces a constant's components in place. Structure is untouched, so the program (TopologyHash) is
	// unchanged even when the new value is an identity the builder would have folded. Returns false for a non-constant.
	bool SetConstant(SlabGraph& graph, ValueId id, std::array<double, 4> value);

	// Supplies a texture node's channels for CPU evaluation, already decoded to linear (as a GPU sRGB view would).
	using TexelSampler = std::function<std::array<double, 4>(const SlabGraph& graph, const ValueNode& textureNode)>;

	// Evaluates a value on the CPU. Unused components are 0; a 1-component result is broadcast to all four.
	std::array<double, 4> EvaluateValue(const SlabGraph& graph, ValueId id, const TexelSampler& sampler);

	// One operation on broadcast-expanded components (a 1-component argument already repeated to 4). Shared by CPU
	// evaluation and constant folding, so a folded constant is exactly what evaluation would give.
	std::array<double, 4> ApplyValueOp(ValueOp op, const std::array<double, 4>& a, const std::array<double, 4>& b, const std::array<double, 4>& t);

	// Number of arguments an operation reads.
	uint32_t ValueOpArity(ValueOp op);

	const char* ValueOpName(ValueOp op);

	// The components a value node produces, or 0 for an invalid id.
	uint8_t ValueComponents(const SlabGraph& graph, ValueId id);

	// Human-readable dump of the graph: textures, values, slabs and the surface tree. Stable output for tests and tools.
	std::string DumpGraph(const SlabGraph& graph);

} // namespace slab
