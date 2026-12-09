#include "SlabCore/SlabValidate.h"

#include "SlabCore/SlabKinds.h"

#include <cstdio>
#include <sstream>

namespace slab {

	namespace {

		class Reporter {
		public:
			explicit Reporter(std::vector<Diagnostic>& out) : m_out(out) {}

			void Error(DiagnosticCode code, DiagnosticSubject subject, uint32_t index, std::string message) {
				m_out.push_back({ Severity::Error, code, subject, index, std::move(message) });
			}
			void Warning(DiagnosticCode code, DiagnosticSubject subject, uint32_t index, std::string message) {
				m_out.push_back({ Severity::Warning, code, subject, index, std::move(message) });
			}

		private:
			std::vector<Diagnostic>& m_out;
		};

		bool BroadcastCompatible(uint8_t a, uint8_t b) {
			return a == 1 || b == 1 || a == b;
		}

		uint8_t Broadcast(uint8_t a, uint8_t b) {
			return a == 1 ? b : (b == 1 ? a : a);
		}

		void ValidateValues(const SlabGraph& graph, Reporter& report) {
			if (graph.values.size() > kMaxValueNodes) {
				report.Error(DiagnosticCode::TooManyNodes, DiagnosticSubject::Graph, kInvalidId,
					"value graph has " + std::to_string(graph.values.size()) + " nodes; the limit is " + std::to_string(kMaxValueNodes));
			}
			for (uint32_t i = 0; i < graph.values.size(); ++i) {
				const ValueNode& v = graph.values[i];
				if (v.components < 1 || v.components > 4) {
					report.Error(DiagnosticCode::ComponentMismatch, DiagnosticSubject::Value, i, "a value has 1 to 4 components");
					continue;
				}
				const uint32_t arity = ValueOpArity(v.op);
				bool argsValid = true;
				for (uint32_t a = 0; a < arity; ++a) {
					if (v.args[a] == kInvalidId || v.args[a] >= i) {
						report.Error(DiagnosticCode::InvalidValueReference, DiagnosticSubject::Value, i,
							"argument " + std::to_string(a) + " must name an earlier value");
						argsValid = false;
					}
				}
				if (v.op == ValueOp::Texture) {
					if (v.texture >= graph.textures.size()) {
						report.Error(DiagnosticCode::InvalidTextureReference, DiagnosticSubject::Value, i, "texture binding out of range");
					}
					for (uint32_t c = 0; c < v.components; ++c) {
						if (v.channels[c] > 3) {
							report.Error(DiagnosticCode::InvalidChannel, DiagnosticSubject::Value, i, "texture channel must be 0..3");
						}
					}
				}
				if (!argsValid || arity == 0) {
					continue;
				}
				const uint8_t c0 = graph.values[v.args[0]].components;
				uint8_t expected = c0;
				if (v.op == ValueOp::Pow) {
					if (graph.values[v.args[1]].components != 1) {
						report.Error(DiagnosticCode::ComponentMismatch, DiagnosticSubject::Value, i, "pow exponent must be a scalar");
						continue;
					}
				} else if (arity >= 2) {
					const uint8_t c1 = graph.values[v.args[1]].components;
					if (!BroadcastCompatible(c0, c1)) {
						report.Error(DiagnosticCode::ComponentMismatch, DiagnosticSubject::Value, i,
							"arguments with " + std::to_string(c0) + " and " + std::to_string(c1) + " components do not broadcast");
						continue;
					}
					expected = Broadcast(c0, c1);
				}
				if (arity == 3) {
					const uint8_t ct = graph.values[v.args[2]].components;
					if (ct != 1 && ct != expected) {
						report.Error(DiagnosticCode::ComponentMismatch, DiagnosticSubject::Value, i, "lerp factor must be a scalar or match its endpoints");
					}
				}
				if (v.components != expected) {
					report.Error(DiagnosticCode::ComponentMismatch, DiagnosticSubject::Value, i,
						"node declares " + std::to_string(v.components) + " components but its arguments give " + std::to_string(expected));
				}
			}
		}

		// Checks a value used as an input: it exists, has an accepted component count, and if it is a constant, lies in
		// [minimum, maximum].
		void CheckInput(const SlabGraph& graph, Reporter& report, DiagnosticSubject subject, uint32_t index, const char* name, ValueId id,
			bool color, double minimum, double maximum) {
			if (id == kInvalidId) {
				report.Error(DiagnosticCode::MissingInput, subject, index, std::string(name) + " is not set");
				return;
			}
			if (id >= graph.values.size()) {
				report.Error(DiagnosticCode::InvalidValueReference, subject, index, std::string(name) + " names a value out of range");
				return;
			}
			const ValueNode& v = graph.values[id];
			const bool componentsOk = color ? (v.components == 1 || v.components == 3) : v.components == 1;
			if (!componentsOk) {
				report.Error(DiagnosticCode::ComponentMismatch, subject, index,
					std::string(name) + (color ? " must have 1 or 3 components" : " must be a scalar"));
			}
			if (v.op == ValueOp::Constant) {
				for (uint32_t c = 0; c < v.components; ++c) {
					if (!(v.constant[c] >= minimum && v.constant[c] <= maximum)) {
						char buffer[96];
						std::snprintf(buffer, sizeof(buffer), " component %u is %g, outside [%g, %g]", c, v.constant[c], minimum, maximum);
						report.Error(DiagnosticCode::ConstantOutOfRange, subject, index, std::string(name) + buffer);
					}
				}
			}
		}

		constexpr double kUnbounded = 1.0e300;

		void ValidateSlabs(const SlabGraph& graph, Reporter& report) {
			for (uint32_t i = 0; i < graph.slabs.size(); ++i) {
				const SlabDesc& s = graph.slabs[i];
				const DiagnosticSubject subject = DiagnosticSubject::Slab;
				CheckInput(graph, report, subject, i, "diffuse albedo", s.diffuseAlbedo, true, 0.0, 1.0);
				CheckInput(graph, report, subject, i, "f0", s.f0, true, 0.0, 1.0);
				CheckInput(graph, report, subject, i, "f90", s.f90, true, 0.0, 1.0);
				CheckInput(graph, report, subject, i, "roughness", s.roughness, false, 0.0, 1.0);
				CheckInput(graph, report, subject, i, "diffuse roughness", s.diffuseRoughness, false, 0.0, 1.0);
				CheckInput(graph, report, subject, i, "emission", s.emission, true, 0.0, kUnbounded);
				if (s.kind == ClosureKind::Fuzz && (s.HasMedium() || s.mediumDistance != kInvalidId)) {
					report.Error(DiagnosticCode::UnsupportedTopology, subject, i, "a fuzz slab has no medium");
				}
				if (s.HasMedium() || s.mediumDistance != kInvalidId) {
					CheckInput(graph, report, subject, i, "medium transmittance", s.mediumTransmittance, true, 0.0, 1.0);
					CheckInput(graph, report, subject, i, "medium distance", s.mediumDistance, false, 1.0e-9, kUnbounded);
				}
				if (s.normal.HasMap()) {
					if (s.normal.texture >= graph.textures.size()) {
						report.Error(DiagnosticCode::InvalidTextureReference, subject, i, "normal map binding out of range");
					} else if (graph.textures[s.normal.texture].usage != TextureUsage::Normal) {
						report.Warning(DiagnosticCode::TextureUsageMismatch, subject, i, "normal map texture is not bound with normal usage");
					}
					for (uint8_t channel : s.normal.channels) {
						if (channel > 3) {
							report.Error(DiagnosticCode::InvalidChannel, subject, i, "normal map channel must be 0..3");
						}
					}
				}
			}
		}

		void ValidateFuzzPlacement(const SlabGraph& graph, Reporter& report);
		void ValidateRegisteredKindPlacement(const SlabGraph& graph, Reporter& report);

		void ValidateNodes(const SlabGraph& graph, Reporter& report, bool placement) {
			if (graph.nodes.size() > kMaxSurfaceNodes) {
				report.Error(DiagnosticCode::TooManyNodes, DiagnosticSubject::Graph, kInvalidId,
					"surface graph has " + std::to_string(graph.nodes.size()) + " nodes; the limit is " + std::to_string(kMaxSurfaceNodes));
			}
			const auto checkChild = [&](uint32_t node, NodeId child, const char* role) {
				if (child == kInvalidId || child >= node) {
					report.Error(DiagnosticCode::InvalidNodeReference, DiagnosticSubject::SurfaceNode, node, std::string(role) + " must name an earlier node");
				}
			};
			for (uint32_t i = 0; i < graph.nodes.size(); ++i) {
				const SurfaceNode& n = graph.nodes[i];
				const DiagnosticSubject subject = DiagnosticSubject::SurfaceNode;
				switch (n.kind) {
				case NodeKind::Slab:
					if (n.slab >= graph.slabs.size()) {
						report.Error(DiagnosticCode::InvalidSlabReference, subject, i, "slab index out of range");
					}
					break;
				case NodeKind::Mix:
					checkChild(i, n.a, "mix input a");
					checkChild(i, n.b, "mix input b");
					CheckInput(graph, report, subject, i, "mix weight", n.weight, false, 0.0, 1.0);
					break;
				case NodeKind::Weight:
					checkChild(i, n.a, "weighted input");
					CheckInput(graph, report, subject, i, "coverage weight", n.weight, false, 0.0, 1.0);
					break;
				case NodeKind::Layer:
					checkChild(i, n.a, "layer top");
					checkChild(i, n.b, "layer bottom");
					CheckInput(graph, report, subject, i, "layer thickness", n.thickness, false, 0.0, kUnbounded);
					break;
				}
			}
			if (graph.root == kInvalidId || graph.root >= graph.nodes.size()) {
				report.Error(DiagnosticCode::InvalidRoot, DiagnosticSubject::Graph, kInvalidId, "the root must name a surface node");
				return;
			}
			// Reachability: walk down from the root. Children are earlier nodes, so one reverse sweep suffices.
			std::vector<bool> reached(graph.nodes.size(), false);
			reached[graph.root] = true;
			for (uint32_t i = static_cast<uint32_t>(graph.nodes.size()); i-- > 0;) {
				if (!reached[i]) {
					continue;
				}
				const SurfaceNode& n = graph.nodes[i];
				for (NodeId child : { n.a, n.b }) {
					if (child < i) {
						reached[child] = true;
					}
				}
			}
			for (uint32_t i = 0; i < graph.nodes.size(); ++i) {
				if (!reached[i]) {
					report.Warning(DiagnosticCode::UnreachableNode, DiagnosticSubject::SurfaceNode, i, "node is not reachable from the root");
				}
			}
			if (placement) {
				ValidateFuzzPlacement(graph, report);
				ValidateRegisteredKindPlacement(graph, report);
			}
		}

		// A fuzz slab is a cover over what lies beneath it: it lies only on a Layer's top, under at most one Weight there.
		void ValidateFuzzPlacement(const SlabGraph& graph, Reporter& report) {
			const auto isFuzzSlab = [&](NodeId id) {
				return id < graph.nodes.size() && graph.nodes[id].kind == NodeKind::Slab && graph.nodes[id].slab < graph.slabs.size()
					&& graph.slabs[graph.nodes[id].slab].kind == ClosureKind::Fuzz;
			};
			const auto isWeightedFuzz = [&](NodeId id) {
				return id < graph.nodes.size() && graph.nodes[id].kind == NodeKind::Weight && isFuzzSlab(graph.nodes[id].a);
			};
			const auto misplaced = [&](NodeId id) {
				report.Error(DiagnosticCode::UnsupportedTopology, DiagnosticSubject::SurfaceNode, id, "a fuzz slab lies only on a Layer's top (W?(fuzz))");
			};
			if (isFuzzSlab(graph.root) || isWeightedFuzz(graph.root)) {
				misplaced(graph.root);
			}
			for (uint32_t i = 0; i < graph.nodes.size(); ++i) {
				const SurfaceNode& n = graph.nodes[i];
				switch (n.kind) {
				case NodeKind::Slab: break;
				case NodeKind::Mix:
					for (NodeId child : { n.a, n.b }) {
						if (isFuzzSlab(child) || isWeightedFuzz(child)) {
							misplaced(child);
						}
					}
					break;
				case NodeKind::Weight:
					// A Weight over a fuzz slab is allowed; its parents are checked as weighted fuzz.
					break;
				case NodeKind::Layer:
					if (isFuzzSlab(n.b) || isWeightedFuzz(n.b)) {
						misplaced(n.b);
					}
					break;
				}
			}
		}

		// A registered closure kind (P5b.5) is stored as closure 0's extension: one per pixel, on the base (the storage header's
		// extensionKind, MaterialPrograms' selection). The base is the slab reached from the root through Weights and Layer
		// bottoms. A registered kind on a Layer's top, under a Mix, or on a second slab would be stored as the base's, or not
		// at all.
		void ValidateRegisteredKindPlacement(const SlabGraph& graph, Reporter& report) {
			if (graph.root >= graph.nodes.size()) {
				return;
			}
			NodeId base = kInvalidId;
			for (NodeId id = graph.root; id < graph.nodes.size();) {
				const SurfaceNode& n = graph.nodes[id];
				if (n.kind == NodeKind::Slab) {
					base = id;
					break;
				}
				if (n.kind == NodeKind::Mix) {
					break; // no single base below a Mix
				}
				const NodeId next = n.kind == NodeKind::Weight ? n.a : n.b;
				if (next >= id) {
					break; // a malformed reference, reported by ValidateNodes
				}
				id = next;
			}
			for (uint32_t i = 0; i < graph.nodes.size(); ++i) {
				const SurfaceNode& n = graph.nodes[i];
				if (n.kind != NodeKind::Slab || n.slab >= graph.slabs.size() || i == base) {
					continue;
				}
				if (IsRegisteredKindId(static_cast<uint32_t>(graph.slabs[n.slab].kind))) {
					report.Error(DiagnosticCode::UnsupportedTopology, DiagnosticSubject::SurfaceNode, i,
						"a registered closure kind lies only on the base: the slab under the root's Weights and Layer bottoms, with no Mix above it");
				}
			}
		}

	} // namespace

	std::vector<Diagnostic> Validate(const SlabGraph& graph, const ValidateOptions& options) {
		std::vector<Diagnostic> diagnostics;
		Reporter report(diagnostics);
		ValidateValues(graph, report);
		ValidateSlabs(graph, report);
		ValidateNodes(graph, report, options.renderPlacement);
		if (graph.ambientOcclusion != kInvalidId) {
			CheckInput(graph, report, DiagnosticSubject::Graph, kInvalidId, "ambient occlusion", graph.ambientOcclusion, false, 0.0, 1.0);
		}
		if (!(graph.visibility.alphaCutoff >= 0.0 && graph.visibility.alphaCutoff <= 1.0)) {
			report.Error(DiagnosticCode::ConstantOutOfRange, DiagnosticSubject::Graph, kInvalidId, "alpha cutoff must lie in [0, 1]");
		}
		return diagnostics;
	}

	bool HasErrors(const std::vector<Diagnostic>& diagnostics) {
		for (const Diagnostic& d : diagnostics) {
			if (d.severity == Severity::Error) {
				return true;
			}
		}
		return false;
	}

	const char* DiagnosticCodeName(DiagnosticCode code) {
		switch (code) {
		case DiagnosticCode::InvalidRoot: return "InvalidRoot";
		case DiagnosticCode::InvalidNodeReference: return "InvalidNodeReference";
		case DiagnosticCode::InvalidValueReference: return "InvalidValueReference";
		case DiagnosticCode::InvalidTextureReference: return "InvalidTextureReference";
		case DiagnosticCode::InvalidSlabReference: return "InvalidSlabReference";
		case DiagnosticCode::MissingInput: return "MissingInput";
		case DiagnosticCode::ComponentMismatch: return "ComponentMismatch";
		case DiagnosticCode::ConstantOutOfRange: return "ConstantOutOfRange";
		case DiagnosticCode::InvalidChannel: return "InvalidChannel";
		case DiagnosticCode::TooManyNodes: return "TooManyNodes";
		case DiagnosticCode::UnreachableNode: return "UnreachableNode";
		case DiagnosticCode::TextureUsageMismatch: return "TextureUsageMismatch";
		case DiagnosticCode::UnsupportedTopology: return "UnsupportedTopology";
		case DiagnosticCode::UnboundedExpansion: return "UnboundedExpansion";
		case DiagnosticCode::UnsupportedVisibilityInput: return "UnsupportedVisibilityInput";
		case DiagnosticCode::EmptySurface: return "EmptySurface";
		case DiagnosticCode::FallbackTaken: return "FallbackTaken";
		}
		return "Unknown";
	}

	std::string FormatDiagnostics(const SlabGraph& graph, const std::vector<Diagnostic>& diagnostics) {
		std::ostringstream out;
		char identity[32];
		std::snprintf(identity, sizeof(identity), "0x%016llx", static_cast<unsigned long long>(graph.sourceIdentity));
		for (const Diagnostic& d : diagnostics) {
			out << (d.severity == Severity::Error ? "error " : "warning ") << DiagnosticCodeName(d.code) << " [" << graph.sourceName << " " << identity << "] ";
			switch (d.subject) {
			case DiagnosticSubject::Graph: out << "graph"; break;
			case DiagnosticSubject::SurfaceNode:
				out << "n" << d.index;
				if (d.index < graph.nodes.size() && !graph.nodes[d.index].sourceLabel.empty()) {
					out << " \"" << graph.nodes[d.index].sourceLabel << "\"";
				}
				break;
			case DiagnosticSubject::Value: out << "v" << d.index; break;
			case DiagnosticSubject::Slab: out << "s" << d.index; break;
			}
			out << ": " << d.message << "\n";
		}
		return out.str();
	}

} // namespace slab
