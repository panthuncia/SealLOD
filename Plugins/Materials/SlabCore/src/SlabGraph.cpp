#include "SlabCore/SlabGraph.h"

#include <algorithm>
#include <cstdio>
#include <sstream>

namespace slab {

	namespace {

		double ComponentOf(const ValueNode& node, uint32_t component) {
			return node.components == 1 ? node.constant[0] : node.constant[(std::min)(component, 3u)];
		}

		const char* KindName(NodeKind kind) {
			switch (kind) {
			case NodeKind::Slab: return "slab";
			case NodeKind::Mix: return "mix";
			case NodeKind::Weight: return "weight";
			case NodeKind::Layer: return "layer";
			}
			return "?";
		}

		const char* AlphaModeName(AlphaMode mode) {
			switch (mode) {
			case AlphaMode::Opaque: return "opaque";
			case AlphaMode::Mask: return "mask";
			case AlphaMode::Blend: return "blend";
			}
			return "?";
		}

		std::string FormatNumber(double v) {
			char buffer[32];
			std::snprintf(buffer, sizeof(buffer), "%.9g", v);
			return buffer;
		}

		std::string FormatValueRef(ValueId id) {
			return id == kInvalidId ? std::string("-") : "v" + std::to_string(id);
		}

		std::string FormatTransform(const UvTransform& t) {
			if (t.IsIdentity()) {
				return {};
			}
			return " xform(offset=" + FormatNumber(t.offset[0]) + "," + FormatNumber(t.offset[1]) + " scale=" + FormatNumber(t.scale[0]) + "," +
				FormatNumber(t.scale[1]) + " rot=" + FormatNumber(t.rotation) + ")";
		}

	} // namespace

	const char* ValueOpName(ValueOp op) {
		switch (op) {
		case ValueOp::Constant: return "const";
		case ValueOp::Texture: return "tex";
		case ValueOp::Multiply: return "mul";
		case ValueOp::Add: return "add";
		case ValueOp::Lerp: return "lerp";
		case ValueOp::OneMinus: return "one_minus";
		case ValueOp::Clamp01: return "clamp01";
		case ValueOp::Divide: return "div";
		case ValueOp::Sqrt: return "sqrt";
		case ValueOp::Pow: return "pow";
		}
		return "?";
	}

	uint32_t ValueOpArity(ValueOp op) {
		switch (op) {
		case ValueOp::Constant:
		case ValueOp::Texture: return 0;
		case ValueOp::OneMinus:
		case ValueOp::Clamp01:
		case ValueOp::Sqrt: return 1;
		case ValueOp::Multiply:
		case ValueOp::Add:
		case ValueOp::Divide:
		case ValueOp::Pow: return 2;
		case ValueOp::Lerp: return 3;
		}
		return 0;
	}

	std::array<double, 4> ApplyValueOp(ValueOp op, const std::array<double, 4>& a, const std::array<double, 4>& b, const std::array<double, 4>& t) {
		std::array<double, 4> r = { 0.0, 0.0, 0.0, 0.0 };
		for (uint32_t c = 0; c < 4; ++c) {
			switch (op) {
			case ValueOp::Multiply: r[c] = a[c] * b[c]; break;
			case ValueOp::Add: r[c] = a[c] + b[c]; break;
			case ValueOp::Lerp: r[c] = a[c] + (b[c] - a[c]) * t[c]; break;
			case ValueOp::OneMinus: r[c] = 1.0 - a[c]; break;
			case ValueOp::Clamp01: r[c] = std::clamp(a[c], 0.0, 1.0); break;
			case ValueOp::Divide: r[c] = b[c] != 0.0 ? a[c] / b[c] : 0.0; break;
			case ValueOp::Sqrt: r[c] = std::sqrt((std::max)(a[c], 0.0)); break;
			case ValueOp::Pow: r[c] = std::pow((std::max)(a[c], 0.0), b[c]); break;
			case ValueOp::Constant:
			case ValueOp::Texture: break;
			}
		}
		return r;
	}

	uint8_t ValueComponents(const SlabGraph& graph, ValueId id) {
		return id < graph.values.size() ? graph.values[id].components : uint8_t(0);
	}

	std::array<double, 4> EvaluateValue(const SlabGraph& graph, ValueId id, const TexelSampler& sampler) {
		std::array<double, 4> result = { 0.0, 0.0, 0.0, 0.0 };
		if (id >= graph.values.size()) {
			return result;
		}
		const ValueNode& node = graph.values[id];
		switch (node.op) {
		case ValueOp::Constant: result = node.constant; break;
		case ValueOp::Texture:
			if (sampler) {
				result = sampler(graph, node);
			}
			break;
		default: {
			std::array<std::array<double, 4>, 3> args{};
			for (uint32_t i = 0; i < ValueOpArity(node.op); ++i) {
				args[i] = EvaluateValue(graph, node.args[i], sampler);
			}
			result = ApplyValueOp(node.op, args[0], args[1], args[2]);
			break;
		}
		}
		if (node.components == 1) {
			result = { result[0], result[0], result[0], result[0] };
		} else {
			for (uint32_t c = node.components; c < 4; ++c) result[c] = 0.0;
		}
		return result;
	}

	bool SetConstant(SlabGraph& graph, ValueId id, std::array<double, 4> value) {
		if (id >= graph.values.size() || graph.values[id].op != ValueOp::Constant) {
			return false;
		}
		graph.values[id].constant = value;
		return true;
	}

	uint32_t SlabGraphBuilder::AddTexture(TextureBinding binding) {
		m_graph.textures.push_back(std::move(binding));
		return static_cast<uint32_t>(m_graph.textures.size() - 1);
	}

	ValueId SlabGraphBuilder::Push(ValueNode node) {
		m_graph.values.push_back(node);
		return static_cast<ValueId>(m_graph.values.size() - 1);
	}

	ValueId SlabGraphBuilder::Constant(double v) {
		ValueNode node;
		node.op = ValueOp::Constant;
		node.components = 1;
		node.constant = { v, v, v, v };
		return Push(node);
	}

	ValueId SlabGraphBuilder::Constant(double r, double g, double b) {
		ValueNode node;
		node.op = ValueOp::Constant;
		node.components = 3;
		node.constant = { r, g, b, 0.0 };
		return Push(node);
	}

	ValueId SlabGraphBuilder::Texture(uint32_t texture, uint8_t channelCount, std::array<uint8_t, 4> channels, uint32_t uvSet, UvTransform uvTransform) {
		ValueNode node;
		node.op = ValueOp::Texture;
		node.components = channelCount;
		node.texture = texture;
		node.channels = channels;
		node.uvSet = uvSet;
		node.uvTransform = uvTransform;
		return Push(node);
	}

	bool SlabGraphBuilder::IsConstant(ValueId id) const {
		return id < m_graph.values.size() && m_graph.values[id].op == ValueOp::Constant;
	}

	bool SlabGraphBuilder::IsConstant(ValueId id, double v) const {
		if (!IsConstant(id)) {
			return false;
		}
		const ValueNode& node = m_graph.values[id];
		for (uint32_t c = 0; c < node.components; ++c) {
			if (node.constant[c] != v) {
				return false;
			}
		}
		return true;
	}

	uint8_t SlabGraphBuilder::BroadcastComponents(ValueId a, ValueId b) const {
		const uint8_t ca = ValueComponents(m_graph, a);
		const uint8_t cb = ValueComponents(m_graph, b);
		if (ca == 1) {
			return cb;
		}
		if (cb == 1) {
			return ca;
		}
		return (std::max)(ca, cb); // a mismatch; validation reports it
	}

	ValueId SlabGraphBuilder::Op(ValueOp op, ValueId a, ValueId b, ValueId t) {
		const std::array<ValueId, 3> args = { a, b, t };
		const uint32_t arity = ValueOpArity(op);
		// Result width: the endpoints broadcast; Pow's exponent and Lerp's factor do not widen it.
		uint8_t components = ValueComponents(m_graph, a);
		if (op == ValueOp::Multiply || op == ValueOp::Add || op == ValueOp::Divide || op == ValueOp::Lerp) {
			components = BroadcastComponents(a, b);
		}
		bool allConstant = true;
		for (uint32_t i = 0; i < arity; ++i) {
			allConstant = allConstant && IsConstant(args[i]);
		}
		if (allConstant) {
			std::array<std::array<double, 4>, 3> values{};
			for (uint32_t i = 0; i < arity; ++i) {
				const ValueNode& n = m_graph.values[args[i]];
				for (uint32_t c = 0; c < 4; ++c) {
					values[i][c] = ComponentOf(n, c);
				}
			}
			ValueNode folded;
			folded.op = ValueOp::Constant;
			folded.components = components;
			folded.constant = ApplyValueOp(op, values[0], values[1], values[2]);
			for (uint32_t c = components; c < 4; ++c) {
				folded.constant[c] = 0.0;
			}
			return Push(folded);
		}
		ValueNode node;
		node.op = op;
		node.components = components;
		node.args = { a, arity >= 2 ? b : kInvalidId, arity >= 3 ? t : kInvalidId };
		return Push(node);
	}

	ValueId SlabGraphBuilder::Multiply(ValueId a, ValueId b) { return Op(ValueOp::Multiply, a, b); }
	ValueId SlabGraphBuilder::Add(ValueId a, ValueId b) { return Op(ValueOp::Add, a, b); }
	ValueId SlabGraphBuilder::Lerp(ValueId a, ValueId b, ValueId t) { return Op(ValueOp::Lerp, a, b, t); }
	ValueId SlabGraphBuilder::OneMinus(ValueId a) { return Op(ValueOp::OneMinus, a); }
	ValueId SlabGraphBuilder::Clamp01(ValueId a) { return Op(ValueOp::Clamp01, a); }
	ValueId SlabGraphBuilder::Divide(ValueId a, ValueId b) { return Op(ValueOp::Divide, a, b); }
	ValueId SlabGraphBuilder::Sqrt(ValueId a) { return Op(ValueOp::Sqrt, a); }
	ValueId SlabGraphBuilder::Pow(ValueId a, ValueId exponent) { return Op(ValueOp::Pow, a, exponent); }

	SlabDesc SlabGraphBuilder::DefaultSlabDesc() {
		SlabDesc desc;
		desc.diffuseAlbedo = Constant(0.8, 0.8, 0.8);
		desc.f0 = Constant(0.04, 0.04, 0.04);
		desc.f90 = Constant(1.0, 1.0, 1.0);
		desc.roughness = Constant(0.5);
		desc.diffuseRoughness = Constant(0.0);
		desc.emission = Constant(0.0, 0.0, 0.0);
		return desc;
	}

	NodeId SlabGraphBuilder::Slab(const SlabDesc& desc, std::string sourceLabel) {
		m_graph.slabs.push_back(desc);
		SurfaceNode node;
		node.kind = NodeKind::Slab;
		node.slab = static_cast<uint32_t>(m_graph.slabs.size() - 1);
		node.sourceLabel = std::move(sourceLabel);
		m_graph.nodes.push_back(std::move(node));
		return static_cast<NodeId>(m_graph.nodes.size() - 1);
	}

	NodeId SlabGraphBuilder::Mix(NodeId a, NodeId b, ValueId weight, std::string sourceLabel) {
		SurfaceNode node;
		node.kind = NodeKind::Mix;
		node.a = a;
		node.b = b;
		node.weight = weight;
		node.sourceLabel = std::move(sourceLabel);
		m_graph.nodes.push_back(std::move(node));
		return static_cast<NodeId>(m_graph.nodes.size() - 1);
	}

	NodeId SlabGraphBuilder::Weight(NodeId a, ValueId weight, std::string sourceLabel) {
		SurfaceNode node;
		node.kind = NodeKind::Weight;
		node.a = a;
		node.weight = weight;
		node.sourceLabel = std::move(sourceLabel);
		m_graph.nodes.push_back(std::move(node));
		return static_cast<NodeId>(m_graph.nodes.size() - 1);
	}

	NodeId SlabGraphBuilder::Layer(NodeId top, NodeId bottom, ValueId thicknessMeters, std::string sourceLabel) {
		SurfaceNode node;
		node.kind = NodeKind::Layer;
		node.a = top;
		node.b = bottom;
		node.thickness = thicknessMeters;
		node.sourceLabel = std::move(sourceLabel);
		m_graph.nodes.push_back(std::move(node));
		return static_cast<NodeId>(m_graph.nodes.size() - 1);
	}

	SlabGraph SlabGraphBuilder::Build() {
		// Drop values nothing reaches (inputs of folded constants), renumbering the rest in order. Arguments precede
		// their users, so one forward pass remaps every reference.
		SlabGraph& g = m_graph;
		std::vector<bool> live(g.values.size(), false);
		const auto mark = [&](ValueId id) {
			if (id < g.values.size()) {
				live[id] = true;
			}
		};
		for (const SlabDesc& s : g.slabs) {
			for (ValueId id : s.Inputs()) {
				mark(id);
			}
		}
		for (const SurfaceNode& n : g.nodes) {
			mark(n.weight);
			mark(n.thickness);
		}
		mark(g.ambientOcclusion);
		for (size_t i = g.values.size(); i-- > 0;) {
			if (!live[i]) {
				continue;
			}
			for (ValueId arg : g.values[i].args) {
				if (arg < i) {
					live[arg] = true;
				}
			}
		}
		std::vector<ValueId> remap(g.values.size(), kInvalidId);
		std::vector<ValueNode> compacted;
		compacted.reserve(g.values.size());
		for (size_t i = 0; i < g.values.size(); ++i) {
			if (!live[i]) {
				continue;
			}
			ValueNode node = g.values[i];
			for (ValueId& arg : node.args) {
				arg = arg < remap.size() ? remap[arg] : kInvalidId;
			}
			remap[i] = static_cast<ValueId>(compacted.size());
			compacted.push_back(node);
		}
		const auto apply = [&](ValueId& id) {
			id = id < remap.size() ? remap[id] : kInvalidId;
		};
		for (SlabDesc& s : g.slabs) {
			for (ValueId* id : s.MutableInputs()) {
				apply(*id);
			}
		}
		for (SurfaceNode& n : g.nodes) {
			apply(n.weight);
			apply(n.thickness);
		}
		apply(g.ambientOcclusion);
		g.values = std::move(compacted);
		return std::move(m_graph);
	}

	void SlabGraphBuilder::SetSource(uint64_t identity, std::string name) {
		m_graph.sourceIdentity = identity;
		m_graph.sourceName = std::move(name);
	}

	std::string DumpGraph(const SlabGraph& graph) {
		std::ostringstream out;
		char identity[32];
		std::snprintf(identity, sizeof(identity), "0x%016llx", static_cast<unsigned long long>(graph.sourceIdentity));
		out << "graph \"" << graph.sourceName << "\" identity=" << identity << "\n";
		out << "visibility alpha=" << AlphaModeName(graph.visibility.alphaMode) << " cutoff=" << FormatNumber(graph.visibility.alphaCutoff)
			<< " two_sided=" << (graph.visibility.twoSided ? 1 : 0) << "\n";
		for (size_t i = 0; i < graph.textures.size(); ++i) {
			const TextureBinding& t = graph.textures[i];
			static const char* kUsage[] = { "color", "scalar", "normal" };
			out << "texture t" << i << " usage=" << kUsage[static_cast<uint32_t>(t.usage)]
				<< " space=" << (t.colorSpace == ColorSpace::Srgb ? "srgb" : "linear") << " path=\"" << t.sourcePath << "\"\n";
		}
		for (size_t i = 0; i < graph.values.size(); ++i) {
			const ValueNode& v = graph.values[i];
			out << "value v" << i << " [" << uint32_t(v.components) << "] = " << ValueOpName(v.op);
			if (v.op == ValueOp::Constant) {
				out << "(";
				for (uint32_t c = 0; c < v.components; ++c) {
					out << (c ? ", " : "") << FormatNumber(v.constant[c]);
				}
				out << ")";
			} else if (v.op == ValueOp::Texture) {
				static const char kChannelNames[] = "rgba";
				out << " t" << v.texture << ".";
				for (uint32_t c = 0; c < v.components; ++c) {
					out << (v.channels[c] < 4 ? kChannelNames[v.channels[c]] : '?');
				}
				out << " uv" << v.uvSet << FormatTransform(v.uvTransform);
			} else {
				for (ValueId arg : v.args) {
					if (arg != kInvalidId) {
						out << " " << FormatValueRef(arg);
					}
				}
			}
			out << "\n";
		}
		for (size_t i = 0; i < graph.slabs.size(); ++i) {
			const SlabDesc& s = graph.slabs[i];
			if (s.kind == ClosureKind::Fuzz) {
				out << "slab s" << i << " fuzz color=" << FormatValueRef(s.diffuseAlbedo) << " roughness=" << FormatValueRef(s.roughness) << "\n";
				continue;
			}
			out << "slab s" << i << " albedo=" << FormatValueRef(s.diffuseAlbedo) << " f0=" << FormatValueRef(s.f0) << " f90=" << FormatValueRef(s.f90)
				<< " roughness=" << FormatValueRef(s.roughness) << " diffuse_roughness=" << FormatValueRef(s.diffuseRoughness)
				<< " emission=" << FormatValueRef(s.emission);
			if (s.HasMedium()) {
				out << " medium=" << FormatValueRef(s.mediumTransmittance) << "@" << FormatValueRef(s.mediumDistance);
			}
			if (s.normal.HasMap()) {
				out << " normal=t" << s.normal.texture << (s.normal.space == NormalSpace::Object ? " object" : " tangent") << " scale=" << FormatNumber(s.normal.scale)
					<< " uv" << s.normal.uvSet << (s.normal.reconstructZ ? " reconstruct_z" : "") << (s.normal.invertGreen ? " invert_green" : "")
					<< (s.normal.negate ? " negate" : "") << FormatTransform(s.normal.uvTransform);
			} else {
				out << " normal=geometric";
			}
			out << "\n";
		}
		for (size_t i = 0; i < graph.nodes.size(); ++i) {
			const SurfaceNode& n = graph.nodes[i];
			out << "node n" << i << " = " << KindName(n.kind);
			switch (n.kind) {
			case NodeKind::Slab: out << " s" << n.slab; break;
			case NodeKind::Mix: out << " n" << n.a << " n" << n.b << " w=" << FormatValueRef(n.weight); break;
			case NodeKind::Weight: out << " n" << n.a << " w=" << FormatValueRef(n.weight); break;
			case NodeKind::Layer: out << " top=n" << n.a << " bottom=n" << n.b << " thickness=" << FormatValueRef(n.thickness); break;
			}
			if (!n.sourceLabel.empty()) {
				out << " \"" << n.sourceLabel << "\"";
			}
			out << "\n";
		}
		out << "root " << (graph.root == kInvalidId ? std::string("-") : "n" + std::to_string(graph.root)) << "\n";
		if (graph.ambientOcclusion != kInvalidId) {
			out << "ambient_occlusion " << FormatValueRef(graph.ambientOcclusion) << "\n";
		}
		return out.str();
	}

} // namespace slab
