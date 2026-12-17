#include "SlabCore/MaterialProgram.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <sstream>
#include <stdexcept>

#include "SlabCore/MaterialNodeDefs.h"

namespace slab::mg {

	std::string ProgramHash::Hex() const {
		static const char *kDigits = "0123456789abcdef";
		std::string s(16, '0');
		for (int i = 0; i < 16; ++i) {
			s[15 - i] = kDigits[(value >> (4 * i)) & 0xf];
		}
		return s;
	}

	const char *ConstantClassName(ConstantClass cls) {
		switch (cls) {
		case ConstantClass::MaterialConstant:
			return "material";
		case ConstantClass::PerFrameDynamic:
			return "per-frame";
		case ConstantClass::PerInstance:
			return "per-instance";
		}
		return "?";
	}

	const char *SliceOutputName(SliceOutput output) {
		switch (output) {
		case SliceOutput::Surface:
			return "surface";
		case SliceOutput::Coverage:
			return "coverage";
		case SliceOutput::Displacement:
			return "displacement";
		case SliceOutput::Occlusion:
			return "occlusion";
		case SliceOutput::Blend:
			return "blend";
		case SliceOutput::SurfaceLite:
			return "surfacelite";
		}
		return "?";
	}

	const char *CoverageClassName(CoverageClass cls) {
		switch (cls) {
		case CoverageClass::Opaque:
			return "0 opaque";
		case CoverageClass::Canonical:
			return "1 canonical";
		case CoverageClass::Bakeable:
			return "2 bakeable";
		case CoverageClass::Programmable:
			return "3 programmable";
		}
		return "?";
	}

	// --- Constant layout --------------------------------------------------------------------------------------------------

	namespace {
		uint32_t MatrixRows(BaseType type) { return type == BaseType::Matrix33 ? 3u : (type == BaseType::Matrix44 ? 4u : 0u); }

		// 32-bit words of a non-matrix slot.
		uint32_t SlotWords(BaseType type) {
			if (type == BaseType::Integer || type == BaseType::Boolean) {
				return 1;
			}
			const uint32_t n = FloatComponents(type);
			if (n == 0 || n > 4) {
				throw std::invalid_argument(std::string("a constant slot cannot hold ") + TypeName(type));
			}
			return n;
		}
	} // namespace

	uint32_t ConstantSlotSize(BaseType type) {
		const uint32_t rows = MatrixRows(type);
		return rows ? rows * 16u : SlotWords(type) * 4u;
	}

	std::vector<uint32_t> PackConstantLayout(std::span<const BaseType> types, uint32_t &size) {
		std::vector<uint8_t> rows; // bit w: word w of the row is taken
		std::vector<uint32_t> offsets;
		offsets.reserve(types.size());
		for (BaseType type : types) {
			const uint32_t matrixRows = MatrixRows(type);
			if (matrixRows) {
				// Whole rows, appended: a matrix row is one float4.
				offsets.push_back(static_cast<uint32_t>(rows.size()) * 16u);
				rows.insert(rows.end(), matrixRows, uint8_t(0xf));
				continue;
			}
			const uint32_t words = SlotWords(type);
			const uint8_t mask = static_cast<uint8_t>((1u << words) - 1u);
			bool placed = false;
			for (uint32_t r = 0; r < rows.size() && !placed; ++r) {
				for (uint32_t w = 0; w + words <= 4; ++w) {
					const uint8_t m = static_cast<uint8_t>(mask << w);
					if ((rows[r] & m) == 0) {
						rows[r] |= m;
						offsets.push_back(r * 16u + w * 4u);
						placed = true;
						break;
					}
				}
			}
			if (!placed) {
				offsets.push_back(static_cast<uint32_t>(rows.size()) * 16u);
				rows.push_back(mask);
			}
		}
		size = static_cast<uint32_t>(rows.size()) * 16u;
		return offsets;
	}

	std::vector<uint8_t> EncodeConstantBlock(const ConstantLayout &layout, std::span<const Value> values) {
		if (values.size() != layout.slots.size()) {
			throw std::invalid_argument("EncodeConstantBlock: one value per slot");
		}
		std::vector<uint8_t> block(layout.size, 0);
		const auto put = [&](uint32_t offset, uint32_t bits) {
			if (offset + 4 > block.size()) {
				throw std::invalid_argument("EncodeConstantBlock: a slot outside the block");
			}
			std::memcpy(block.data() + offset, &bits, 4);
		};
		for (size_t s = 0; s < layout.slots.size(); ++s) {
			const ConstantSlot &slot = layout.slots[s];
			const Value &v = values[s];
			if (v.type != slot.type) {
				throw std::invalid_argument("EncodeConstantBlock: slot " + slot.name + " is " + TypeName(slot.type) + ", the value " + TypeName(v.type));
			}
			if (slot.type == BaseType::Integer) {
				put(slot.offset, std::bit_cast<uint32_t>(v.i));
			} else if (slot.type == BaseType::Boolean) {
				put(slot.offset, v.b ? 1u : 0u);
			} else if (const uint32_t rows = MatrixRows(slot.type)) {
				for (uint32_t r = 0; r < rows; ++r) {
					for (uint32_t c = 0; c < rows; ++c) {
						put(slot.offset + r * 16u + c * 4u, std::bit_cast<uint32_t>(static_cast<float>(v.f[r * rows + c])));
					}
				}
			} else {
				for (uint32_t c = 0; c < v.Components(); ++c) {
					put(slot.offset + c * 4u, std::bit_cast<uint32_t>(static_cast<float>(v.f[c])));
				}
			}
		}
		return block;
	}

	std::vector<Value> DecodeConstantBlock(const ConstantLayout &layout, std::span<const uint8_t> block) {
		std::vector<Value> values;
		values.reserve(layout.slots.size());
		const auto get = [&](uint32_t offset) {
			if (offset + 4 > block.size()) {
				throw std::invalid_argument("DecodeConstantBlock: the block is shorter than the layout");
			}
			uint32_t bits = 0;
			std::memcpy(&bits, block.data() + offset, 4);
			return bits;
		};
		for (const ConstantSlot &slot : layout.slots) {
			Value v = Value::Of(slot.type);
			if (slot.type == BaseType::Integer) {
				v.i = std::bit_cast<int32_t>(get(slot.offset));
			} else if (slot.type == BaseType::Boolean) {
				v.b = get(slot.offset) != 0;
			} else if (const uint32_t rows = MatrixRows(slot.type)) {
				for (uint32_t r = 0; r < rows; ++r) {
					for (uint32_t c = 0; c < rows; ++c) {
						v.f[r * rows + c] = std::bit_cast<float>(get(slot.offset + r * 16u + c * 4u));
					}
				}
			} else {
				for (uint32_t c = 0; c < v.Components(); ++c) {
					v.f[c] = std::bit_cast<float>(get(slot.offset + c * 4u));
				}
			}
			values.push_back(std::move(v));
		}
		return values;
	}

	// --- Program ----------------------------------------------------------------------------------------------------------

	const ProgramSlice *Program::FindSlice(std::string_view name) const {
		for (const ProgramSlice &s : slices) {
			if (s.name == name) {
				return &s;
			}
		}
		return nullptr;
	}

	const ProgramFit *Program::FindFit(std::string_view preset) const {
		for (const ProgramFit &f : fits) {
			if (f.preset == preset) {
				return &f;
			}
		}
		return nullptr;
	}

	MaterialGraph InstantiateProgram(const Program &program, const Instance &instance, InstanceValues which) {
		if (instance.program != program.hash) {
			throw std::invalid_argument("InstantiateProgram: the instance is of program " + instance.program.Hex() + ", not " + program.hash.Hex());
		}
		const ConstantLayout &layout = program.Constants();
		if (instance.values.size() != layout.slots.size() || instance.bindings.size() != program.roles.size()) {
			throw std::invalid_argument("InstantiateProgram: the instance does not match the program's layout");
		}
		MaterialGraph g = program.canonical;
		const std::vector<Value> values = which == InstanceValues::Exact ? instance.values : DecodeConstantBlock(layout, instance.block);
		for (size_t s = 0; s < layout.slots.size(); ++s) {
			for (uint32_t literal : layout.slots[s].literals) {
				g.literals.at(literal) = values[s];
			}
		}
		for (size_t r = 0; r < program.roles.size(); ++r) {
			const RoleBinding &b = instance.bindings[r];
			for (const RoleUse &use : program.roles[r].uses) {
				Value &v = g.literals.at(use.literal);
				switch (use.field) {
				case RoleUse::Field::File:
					v.s = b.file;
					break;
				case RoleUse::Field::UAddressMode:
					v.s = b.uaddressmode;
					break;
				case RoleUse::Field::VAddressMode:
					v.s = b.vaddressmode;
					break;
				case RoleUse::Field::FilterType:
					v.s = b.filtertype;
					break;
				}
			}
		}
		return g;
	}

	std::string DescribeProgram(const Program &p) {
		std::ostringstream out;
		out << "program " << p.hash.Hex() << " (" << p.canonical.name << ")\n";
		out << "  nodes " << p.statistics.canonicalNodes << " (source " << p.statistics.sourceNodes << ", calls inlined " << p.statistics.inlinedCalls
			<< ", folded " << p.statistics.folded << ", endpoints " << p.statistics.endpoints << ", merged " << p.statistics.merged << ")\n";
		out << "  alpha " << AlphaModeName(p.alphaMode) << (p.twoSided ? " two-sided" : "") << ", coverage class " << CoverageClassName(p.coverage.cls);
		if (!p.coverage.reason.empty()) {
			out << " (" << p.coverage.reason << ")";
		}
		out << "\n";
		const SurfaceShape &s = p.surface;
		out << "  surface: closures " << s.closures << ", covers " << s.covers << ", layers " << s.layers << ", mixes " << s.mixes << ", extra bases "
			<< s.extraBases << ", glints " << s.glints << (s.customSurfaces ? ", custom surfaces " + std::to_string(s.customSurfaces) : std::string()) << ", kinds 0x" << std::hex << s.kinds << std::dec << ", record " << s.recordBytes << " B"
			<< (s.maySimple ? ", may be simple" : "") << (s.exceedsRecord ? ", exceeds layout 7" : "") << "\n";
		for (uint32_t c = 0; c < kConstantClassCount; ++c) {
			const ConstantLayout &l = p.layouts[c];
			if (l.slots.empty()) {
				continue;
			}
			out << "  " << ConstantClassName(static_cast<ConstantClass>(c)) << " block " << l.size << " B:";
			for (const ConstantSlot &slot : l.slots) {
				out << " " << slot.offset << ":" << TypeName(slot.type);
			}
			out << "\n";
		}
		out << "  roles " << p.roles.size() << "\n";
		for (const ProgramSlice &sl : p.slices) {
			if (!sl.present) {
				continue;
			}
			out << "  slice " << sl.name << ": nodes " << sl.nodes << ", samples " << sl.samples << ", requirements 0x" << std::hex << sl.requirements.bits
				<< std::dec;
			for (const std::string &st : sl.requirements.streams) {
				out << " " << st;
			}
			out << ", slots " << sl.slots.size() << ", roles " << sl.roles.size() << "\n";
		}
		if (p.derivatives.dualNodes > 0 || !p.derivatives.consumers.empty()) {
			out << "  derivatives: consumers " << p.derivatives.consumers.size() << ", dual nodes " << p.derivatives.dualNodes << ", three-point "
				<< p.derivatives.finiteNodes << ", subgraphs " << p.derivatives.threePointSubgraphs << ", seeds";
			for (const std::string &seed : p.derivatives.seeds) {
				out << " " << seed;
			}
			out << "\n";
		}
		for (const ProgramFit &f : p.fits) {
			out << "  fit " << f.preset << " (" << f.budget.closures << "/" << f.budget.covers << "/" << f.budget.recordBytes << " B): " << f.plan.Describe()
				<< ", record " << f.recordBytes << " B" << (f.plan.withinBudget ? "" : ", over budget") << "\n";
		}
		if (p.fitted) {
			out << "  fit surfacelite: " << p.surfaceLite.plan.Describe() << ", record " << p.surfaceLite.recordBytes << " B\n";
		}
		for (const ProgramOverlayFit &o : p.overlayFits) {
			out << "  overlay " << o.source << " " << o.preset << ": " << o.plan.Describe() << (o.plan.endpointExact ? "" : ", endpoints inexact") << "\n";
		}
		if (p.family.valid) {
			out << "  family " << p.family.function << "@" << p.family.version << " id " << std::hex << p.family.id << std::dec << " mask 0x" << std::hex
				<< p.family.presentMask << std::dec << " of " << p.family.optionalInputs.size() << ", maximal " << p.family.maximal.Hex() << "\n";
		}
		return out.str();
	}

	// --- The displacement bound (W18) --------------------------------------------------------------------------------------

	namespace {
		struct Interval {
			double lo = -std::numeric_limits<double>::infinity();
			double hi = std::numeric_limits<double>::infinity();
		};
		using Range = std::array<Interval, 4>;
		constexpr double kInf = std::numeric_limits<double>::infinity();

		Interval Exact(double v) { return { v, v }; }
		Interval Hull(Interval a, Interval b) { return { (std::min)(a.lo, b.lo), (std::max)(a.hi, b.hi) }; }
		bool Finite(Interval a) { return std::isfinite(a.lo) && std::isfinite(a.hi); }
		Interval AddI(Interval a, Interval b) { return { a.lo + b.lo, a.hi + b.hi }; }
		Interval SubI(Interval a, Interval b) { return { a.lo - b.hi, a.hi - b.lo }; }
		double SafeProduct(double a, double b) { return (a == 0.0 || b == 0.0) ? 0.0 : a * b; }
		Interval MulI(Interval a, Interval b) {
			const double p[] = { SafeProduct(a.lo, b.lo), SafeProduct(a.lo, b.hi), SafeProduct(a.hi, b.lo), SafeProduct(a.hi, b.hi) };
			return { *std::min_element(std::begin(p), std::end(p)), *std::max_element(std::begin(p), std::end(p)) };
		}
		Interval DivI(Interval a, Interval b) {
			if (b.lo <= 0.0 && b.hi >= 0.0) return {};
			return MulI(a, { 1.0 / b.hi, 1.0 / b.lo });
		}
		Interval MinI(Interval a, Interval b) { return { (std::min)(a.lo, b.lo), (std::min)(a.hi, b.hi) }; }
		Interval MaxI(Interval a, Interval b) { return { (std::max)(a.lo, b.lo), (std::max)(a.hi, b.hi) }; }
		Interval AbsI(Interval a) {
			if (a.lo >= 0.0) return a;
			if (a.hi <= 0.0) return { -a.hi, -a.lo };
			return { 0.0, (std::max)(-a.lo, a.hi) };
		}

		class BoundEvaluator {
		  public:
			BoundEvaluator(const MaterialGraph &graph, const HostValueRanges &hostValues) : m_g(graph), m_hostValues(hostValues) {}

			// The range of a node output, per component (unbounded components where it is not known).
			Range Of(Port port) {
				const auto key = std::make_pair(port.node, port.output);
				if (const auto it = m_memo.find(key); it != m_memo.end()) return it->second;
				m_memo[key] = Range{}; // a cycle cannot occur (the body is a DAG); unbounded meanwhile
				const Range r = Compute(port);
				m_memo[key] = r;
				return r;
			}

			uint32_t Components(Port port) const {
				const Node &n = m_g.body.nodes[port.node];
				const uint32_t c = port.output < n.outputCount ? FloatComponents(m_g.body.outputTypes[n.firstOutput + port.output].base) : 0u;
				return (std::min)(c, 4u);
			}

		  private:
			// An input by name: its range (a literal's exact components, a connection's node range), its component count.
			bool Input(NodeId id, std::string_view name, Range &out, uint32_t &components, const Value **literal = nullptr) {
				const Node &n = m_g.body.nodes[id];
				const std::vector<std::string> names = InputNamesOf(m_g, m_g.body, id);
				for (uint32_t k = 0; k < n.inputCount && k < names.size(); ++k) {
					if (names[k] != name) continue;
					const slab::mg::Input &in = m_g.body.inputs[n.firstInput + k];
					if (in.source == InputSource::Connection) {
						out = Of(in.port);
						components = Components(in.port);
						return true;
					}
					if (in.literal >= m_g.literals.size()) return false;
					return Literal(m_g.literals[in.literal], out, components, literal);
				}
				// An input the node does not carry takes its definition's value (a clamp's low 0 and high 1), unless it reads a
				// geometric property.
				if (n.cls == NodeClass::Value && n.def < NodeDefs().size()) {
					for (const NodeDefInput &d : GetNodeDef(n.def).inputs) {
						if (d.name == name && d.defaultGeomprop.empty() && (d.defaultValue.Components() != 0 || d.defaultValue.type == BaseType::Integer))
							return Literal(d.defaultValue, out, components, literal);
					}
				}
				return false;
			}
			static bool Literal(const Value &v, Range &out, uint32_t &components, const Value **literal) {
				if (literal) *literal = &v;
				components = (std::min)(v.Components(), 4u);
				out = Range{};
				for (uint32_t c = 0; c < components; ++c) out[c] = Exact(v.f[c]);
				if (components == 0 && v.type == BaseType::Integer) {
					out[0] = Exact(double(v.i));
					components = 1;
				}
				return true;
			}
			// A float input broadcast to `components` (a scalar applies to every component).
			Range Operand(NodeId id, std::string_view name, uint32_t components, bool &ok) {
				Range r{};
				uint32_t c = 0;
				if (!Input(id, name, r, c)) {
					ok = false;
					return r;
				}
				if (c == 1) for (uint32_t i = 1; i < components; ++i) r[i] = r[0];
				return r;
			}

			Range Compute(Port port) {
				Range out{};
				const Node &n = m_g.body.nodes[port.node];
				if (n.cls == NodeClass::External && n.external < m_g.externals.size()) {
					// A host value whose range the host states (W37); any other external value is unbounded.
					const ExternalDecl &decl = m_g.externals[n.external];
					if (decl.read != ExternalRead::Value) return out;
					if (const auto it = m_hostValues.find(decl.name); it != m_hostValues.end()) out.fill({ it->second.low, it->second.high });
					return out;
				}
				if (n.cls != NodeClass::Value || n.def >= NodeDefs().size()) return out; // externals, custom nodes, folds: unbounded
				const NodeDef &def = GetNodeDef(n.def);
				const uint32_t components = (std::max)(Components(port), 1u);
				bool ok = true;
				const auto each = [&](auto f) {
					for (uint32_t c = 0; c < components; ++c) out[c] = f(c);
				};
				switch (def.op) {
				case Op::Constant: {
					uint32_t c = 0;
					if (!Input(port.node, "value", out, c)) return Range{};
					return out;
				}
				case Op::Convert: {
					Range in{};
					uint32_t c = 0;
					if (!Input(port.node, "in", in, c) || c == 0) return Range{};
					each([&](uint32_t i) { return in[(std::min)(i, c - 1u)]; });
					return out;
				}
				case Op::Extract: {
					Range in{};
					uint32_t c = 0;
					const Value *index = nullptr;
					Range indexRange{};
					uint32_t ic = 0;
					if (!Input(port.node, "in", in, c) || !Input(port.node, "index", indexRange, ic, &index) || !index) return Range{};
					const int32_t i = index->i;
					if (i < 0 || uint32_t(i) >= c) return Range{};
					out[0] = in[uint32_t(i)];
					return out;
				}
				case Op::Combine2:
				case Op::Combine3:
				case Op::Combine4: {
					static constexpr std::string_view kNames[] = { "in1", "in2", "in3", "in4" };
					uint32_t at = 0;
					for (const std::string_view name : kNames) {
						Range in{};
						uint32_t c = 0;
						if (!Input(port.node, name, in, c)) break;
						for (uint32_t i = 0; i < c && at < 4; ++i) out[at++] = in[i];
					}
					return out;
				}
				case Op::Add:
				case Op::Subtract:
				case Op::Multiply:
				case Op::Divide:
				case Op::Min:
				case Op::Max: {
					const Range a = Operand(port.node, "in1", components, ok);
					const Range b = Operand(port.node, "in2", components, ok);
					if (!ok) return Range{};
					each([&](uint32_t c) {
						switch (def.op) {
						case Op::Add: return AddI(a[c], b[c]);
						case Op::Subtract: return SubI(a[c], b[c]);
						case Op::Multiply: return MulI(a[c], b[c]);
						case Op::Divide: return DivI(a[c], b[c]);
						case Op::Min: return MinI(a[c], b[c]);
						default: return MaxI(a[c], b[c]);
						}
					});
					return out;
				}
				case Op::Absval: {
					const Range a = Operand(port.node, "in", components, ok);
					if (!ok) return Range{};
					each([&](uint32_t c) { return AbsI(a[c]); });
					return out;
				}
				case Op::Clamp: {
					const Range x = Operand(port.node, "in", components, ok);
					const Range low = Operand(port.node, "low", components, ok);
					const Range high = Operand(port.node, "high", components, ok);
					if (!ok) return Range{};
					each([&](uint32_t c) { return MinI(MaxI(x[c], low[c]), high[c]); });
					return out;
				}
				case Op::Mix: {
					const Range fg = Operand(port.node, "fg", components, ok);
					const Range bg = Operand(port.node, "bg", components, ok);
					const Range mix = Operand(port.node, "mix", components, ok);
					if (!ok) return Range{};
					// fg * mix + bg * (1 - mix)
					each([&](uint32_t c) { return AddI(MulI(fg[c], mix[c]), MulI(bg[c], SubI(Exact(1.0), mix[c]))); });
					return out;
				}
				case Op::Remap: {
					const Range x = Operand(port.node, "in", components, ok);
					const Range inLow = Operand(port.node, "inlow", components, ok);
					const Range inHigh = Operand(port.node, "inhigh", components, ok);
					const Range outLow = Operand(port.node, "outlow", components, ok);
					const Range outHigh = Operand(port.node, "outhigh", components, ok);
					if (!ok) return Range{};
					each([&](uint32_t c) {
						return AddI(outLow[c], MulI(DivI(SubI(x[c], inLow[c]), SubI(inHigh[c], inLow[c])), SubI(outHigh[c], outLow[c])));
					});
					return out;
				}
				case Op::Smoothstep:
					each([&](uint32_t) { return Interval{ 0.0, 1.0 }; });
					return out;
				case Op::Ifgreater:
				case Op::Ifgreatereq:
				case Op::Ifequal: {
					const Range a = Operand(port.node, "in1", components, ok);
					const Range b = Operand(port.node, "in2", components, ok);
					if (!ok) return Range{};
					each([&](uint32_t c) { return Hull(a[c], b[c]); });
					return out;
				}
				default:
					return Range{}; // texels, geometric and application values, everything else: unbounded
				}
			}

			const MaterialGraph &m_g;
			const HostValueRanges &m_hostValues;
			std::map<std::pair<NodeId, uint32_t>, Range> m_memo;
		};
	} // namespace

	std::optional<double> DisplacementBound(const MaterialGraph &graph, const HostValueRanges &hostValues) {
		const Port port = graph.outputs.displacement;
		if (!port.Valid() || port.node >= graph.body.nodes.size()) return std::nullopt;
		BoundEvaluator evaluator(graph, hostValues);
		const Range r = evaluator.Of(port);
		const uint32_t components = (std::max)(evaluator.Components(port), 1u);
		double squared = 0.0;
		for (uint32_t c = 0; c < components; ++c) {
			if (!Finite(r[c])) return std::nullopt;
			const double m = (std::max)(std::abs(r[c].lo), std::abs(r[c].hi));
			squared += m * m;
		}
		return std::sqrt(squared);
	}

	std::optional<double> DisplacementBound(const Program &program, const Instance &instance, const HostValueRanges &hostValues) {
		if (!program.canonical.outputs.displacement.Valid()) return std::nullopt;
		return DisplacementBound(InstantiateProgram(program, instance, InstanceValues::Block), hostValues);
	}

} // namespace slab::mg
