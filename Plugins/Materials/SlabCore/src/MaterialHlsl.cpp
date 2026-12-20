#include "SlabCore/MaterialHlsl.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <format>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>

#include "SlabCore/MaterialDerivatives.h"
#include "SlabCore/MaterialFeedback.h"
#include "SlabCore/MaterialNodeImport.h"
#include "SlabCore/SlabKinds.h"

namespace slab::mg {

	namespace {

		using std::string;

		constexpr const char *kSwizzle = "xyzw";

		// A closure kind's record inputs, in floats (what its EncodeRecord takes).
		uint32_t ClosureRecordFloats(uint32_t schema) {
			uint32_t floats = 0;
			for (const KindSchemaInput &si : GetKindSchema(schema).inputs) {
				if (si.role == KindInputRole::Record) {
					floats += std::max(FloatComponents(si.type.base), 1u);
				}
			}
			return floats;
		}

		uint64_t Fnv64(uint64_t h, const void *data, size_t size) {
			const auto *p = static_cast<const uint8_t *>(data);
			for (size_t i = 0; i < size; ++i) {
				h = (h ^ p[i]) * 1099511628211ull;
			}
			return h;
		}

		string Hex16(uint64_t v) {
			static const char *kDigits = "0123456789abcdef";
			string s(16, '0');
			for (int i = 0; i < 16; ++i) {
				s[15 - i] = kDigits[(v >> (4 * i)) & 0xf];
			}
			return s;
		}

		bool IsColorType(BaseType t) { return t == BaseType::Color3 || t == BaseType::Color4; }

		// The HLSL type of a value; empty for types that are static (strings, handles) or structure (surfaces).
		const char *HlslType(BaseType t) {
			switch (t) {
			case BaseType::Boolean: return "bool";
			case BaseType::Integer: return "int";
			case BaseType::Float: return "float";
			case BaseType::Vector2: return "float2";
			case BaseType::Color3:
			case BaseType::Vector3: return "float3";
			case BaseType::Color4:
			case BaseType::Vector4: return "float4";
			case BaseType::Matrix33: return "float3x3";
			case BaseType::Matrix44: return "float4x4";
			default: return "";
			}
		}
		bool Emitted(BaseType t) { return HlslType(t)[0] != 0; }
		bool IsFloatVector(BaseType t) { return IsFloatValued(t) && !IsMatrix(t); }
		uint32_t VectorSize(BaseType t) { return IsFloatVector(t) ? FloatComponents(t) : 1u; }

		string FloatLiteral(double x) {
			const float f = static_cast<float>(x);
			if (std::isnan(f)) {
				return "asfloat(0x7fc00000u)";
			}
			if (std::isinf(f)) {
				return f > 0.0f ? "asfloat(0x7f800000u)" : "asfloat(0xff800000u)";
			}
			char buffer[64];
			std::snprintf(buffer, sizeof(buffer), "%.9g", static_cast<double>(f));
			string s = buffer;
			if (s.find_first_of(".e") == string::npos) {
				s += ".0";
			}
			s += "f";
			return s[0] == '-' ? "(" + s + ")" : s;
		}

		string IntLiteral(int32_t i) {
			if (i == INT32_MIN) {
				return "int(0x80000000u)";
			}
			return i < 0 ? "(" + std::to_string(i) + ")" : std::to_string(i);
		}

		string Zero(BaseType t) {
			switch (t) {
			case BaseType::Boolean: return "false";
			case BaseType::Integer: return "0";
			case BaseType::Float: return "0.0f";
			default: return Emitted(t) ? std::format("(({})0.0f)", HlslType(t)) : "0";
			}
		}

		// A literal's text in its own type.
		string LiteralText(const Value &v) {
			switch (v.type) {
			case BaseType::Boolean: return v.b ? "true" : "false";
			case BaseType::Integer: return IntLiteral(v.i);
			case BaseType::Float: return FloatLiteral(v.f[0]);
			default: break;
			}
			const uint32_t n = FloatComponents(v.type);
			if (n == 0) {
				return "0";
			}
			string s = string(HlslType(v.type)) + "(";
			for (uint32_t k = 0; k < n; ++k) {
				s += (k ? ", " : "") + FloatLiteral(v.f[k]);
			}
			return s + ")";
		}

		// A value of type `from` read as `to` by the reference's Component rule: a scalar broadcasts, a vector's missing
		// components are 0, extra ones are dropped; a scalar of a vector is its first component.
		string Bcast(const string &e, BaseType from, BaseType to) {
			if (from == to || string(HlslType(from)) == HlslType(to) || !Emitted(to)) {
				return e;
			}
			const bool fromScalar = from == BaseType::Float || from == BaseType::Integer || from == BaseType::Boolean;
			const auto scalarOf = [&]() -> string {
				if (from == BaseType::Boolean) {
					return "(" + e + " ? 1.0f : 0.0f)";
				}
				if (from == BaseType::Integer) {
					return "float(" + e + ")";
				}
				if (from == BaseType::Float) {
					return e;
				}
				return "(" + e + ").x";
			};
			switch (to) {
			case BaseType::Float: return scalarOf();
			case BaseType::Integer: return from == BaseType::Boolean ? "(" + e + " ? 1 : 0)" : "MaterialsToInt(" + scalarOf() + ")";
			case BaseType::Boolean: return "(" + scalarOf() + " != 0.0f)";
			default: break;
			}
			if (IsMatrix(to) || IsMatrix(from)) {
				return e;
			}
			const uint32_t n = FloatComponents(to);
			if (fromScalar) {
				return std::format("(({})({}))", HlslType(to), scalarOf());
			}
			const uint32_t m = FloatComponents(from);
			if (m >= n) {
				return "(" + e + ")." + string(kSwizzle, n);
			}
			string s = string(HlslType(to)) + "(" + e;
			for (uint32_t k = m; k < n; ++k) {
				s += ", 0.0f";
			}
			return s + ")";
		}

		// The value of a slot from its 16-byte rows ("q" names a row variable per row: rowVar(r)).
		string SlotRead(BaseType type, uint32_t offset, const std::function<string(uint32_t)> &rowVar) {
			const uint32_t r = offset / 16, c = (offset % 16) / 4;
			const string row = rowVar(r);
			switch (type) {
			case BaseType::Boolean: return std::format("({}.{} != 0u)", row, kSwizzle[c]);
			case BaseType::Integer: return std::format("asint({}.{})", row, kSwizzle[c]);
			case BaseType::Matrix33:
				return std::format("float3x3(asfloat({}.xyz), asfloat({}.xyz), asfloat({}.xyz))", row, rowVar(r + 1), rowVar(r + 2));
			case BaseType::Matrix44: return std::format("float4x4(asfloat({}), asfloat({}), asfloat({}), asfloat({}))", row, rowVar(r + 1), rowVar(r + 2), rowVar(r + 3));
			default: break;
			}
			const uint32_t n = FloatComponents(type);
			return std::format("asfloat({}.{})", row, string(kSwizzle + c, n));
		}

		// Decoding a colour from `space` to the working space (MaterialTypes.cpp DecodeToWorking): a transfer function and a
		// matrix. The matrix's columns are the decoded basis vectors (every transfer maps 0 to 0 and 1 to 1).
		string DecodeColor(const string &e, BaseType type, ColorSpace space) {
			if (!IsColorType(type) || IsIdentityColorSpace(space)) {
				return e;
			}
			const string rgb = type == BaseType::Color4 ? "(" + e + ").xyz" : e;
			string t;
			switch (space) {
			case ColorSpace::SrgbRec709:
			case ColorSpace::SrgbAp1:
			case ColorSpace::SrgbP3D65: t = "MaterialsSrgbDecode(" + rgb + ")"; break;
			case ColorSpace::G24Rec709: t = "MaterialsGammaDecode(" + rgb + ", 2.4f)"; break;
			case ColorSpace::G22Rec709:
			case ColorSpace::G22Ap1: t = "MaterialsGammaDecode(" + rgb + ", 2.2f)"; break;
			case ColorSpace::G18Rec709: t = "MaterialsGammaDecode(" + rgb + ", 1.8f)"; break;
			case ColorSpace::G22AdobeRgb: t = "MaterialsGammaDecode(" + rgb + ", " + FloatLiteral(563.0 / 256.0) + ")"; break;
			default: t = rgb; break;
			}
			std::array<std::array<double, 3>, 3> columns{};
			bool identity = true;
			for (int i = 0; i < 3; ++i) {
				std::array<double, 3> e3{};
				e3[i] = 1.0;
				columns[i] = DecodeToWorking(space, e3);
				for (int r = 0; r < 3; ++r) {
					identity = identity && std::abs(columns[i][r] - (r == i ? 1.0 : 0.0)) < 1e-12;
				}
			}
			string out = t;
			if (!identity) {
				string m = "float3x3(";
				for (int r = 0; r < 3; ++r) {
					for (int c = 0; c < 3; ++c) {
						m += (r || c ? ", " : "") + FloatLiteral(columns[c][r]);
					}
				}
				out = "mul(" + m + "), " + t + ")";
			}
			return type == BaseType::Color4 ? "float4(" + out + ", (" + e + ").w)" : out;
		}

		// A float4 a host returned, read as `type` (MaterialReference.cpp Reshape: leading components).
		string FromFloat4(const string &q, BaseType type) {
			switch (type) {
			case BaseType::Boolean: return "(" + q + ".x != 0.0f)";
			case BaseType::Integer: return "MaterialsToInt(" + q + ".x)";
			default: break;
			}
			const uint32_t n = FloatComponents(type);
			return n == 4 ? q : q + "." + string(kSwizzle, n);
		}

		// --- The surface as the generated code builds it ---

		struct STree {
			enum class K { Closure, Field, Merged, Mix, Weight, Layer } k = K::Closure;
			NodeId node = kInvalid;
			int a = -1, b = -1;	 // Mix: a bg (side 0), b fg (side 1). Weight: a. Layer: a top, b base (may be -1)
			string w;			 // Mix, Weight: the weight variable; Layer: the thickness variable
			string wid;			 // the weight's identity (shared weights: Materials_Normal_Form.md N6)
			bool inverted = false; // Weight: reads 1 - w (a Mix whose fg side is empty)
			string var;			 // leaves: the closure variable
			ClosureKind kind = ClosureKind::Slab;
			uint32_t schema = kInvalid;
			string label;
			// Leaves: the registered extensions an extension node gave it, in storage order after the glint (inner first), and
			// each one's parameter floats; staticGlint: the leaf's glint is the literal true (the compiler's ClosureExtensions rule).
			std::vector<uint32_t> extensions;
			std::vector<uint32_t> extensionComponents;
			std::vector<bool> extensionGated; // per extension: behind a runtime gate (D193 (b))
			bool staticGlint = false;
			string source; // Merged pending: the other closure's variable
			string m;	   // Merged pending: the mix weight
			bool pending = false;
		};

		struct Flattened {
			struct Leaf {
				int tree = -1;
				string weight;
				string crossing;
				std::vector<HlslPathStep> path;
			};
			std::vector<Leaf> leaves;
			std::vector<std::pair<SplitKind, string>> splits; // kind, weight variable
		};

	} // namespace

	uint64_t ProgramSourceKey(const ProgramHash &program) {
		uint64_t h = 1469598103934665603ull;
		const char tag[] = "materials-hlsl";
		h = Fnv64(h, tag, sizeof(tag) - 1);
		h = Fnv64(h, &program.value, sizeof(program.value));
		h = Fnv64(h, &kHlslGeneratorVersion, sizeof(kHlslGeneratorVersion));
		if (!RuntimeGates()) {
			const char off[] = "no-runtime-gates";
			h = Fnv64(h, off, sizeof(off) - 1);
		}
		return h;
	}

	namespace {
		std::atomic<bool> g_runtimeGates{true};
	} // namespace

	void SetRuntimeGates(bool enabled) { g_runtimeGates.store(enabled, std::memory_order_relaxed); }
	bool RuntimeGates() { return g_runtimeGates.load(std::memory_order_relaxed); }

	std::string ProgramSourceFileName(const ProgramHash &program) { return "p_" + Hex16(ProgramSourceKey(program)) + ".hlsli"; }

	uint32_t ClosedGateMask(const GeneratedProgram &program, std::span<const uint8_t> block) {
		uint32_t mask = 0;
		for (size_t i = 0; i < program.gates.size() && i < 32; ++i) {
			for (uint32_t offset : program.gates[i].offsets) {
				float value = 1.0f;
				if (size_t{offset} + sizeof(float) <= block.size()) {
					std::memcpy(&value, block.data() + offset, sizeof(float));
				}
				if (value == 0.0f) {
					mask |= 1u << i;
				}
			}
		}
		return mask;
	}

	namespace {
		// The first words of a generated program file (GenerateProgramHlsl), before its generator version.
		constexpr std::string_view kProgramSourceHeader = "// Generated by SlabCore GenerateProgramHlsl (generator ";
	} // namespace

	std::optional<uint32_t> ProgramSourceGeneratorVersion(std::string_view text) {
		if (!text.starts_with(kProgramSourceHeader)) return std::nullopt;
		text.remove_prefix(kProgramSourceHeader.size());
		uint32_t version = 0;
		size_t digits = 0;
		for (; digits < text.size() && digits < 9 && text[digits] >= '0' && text[digits] <= '9'; ++digits) version = version * 10u + uint32_t(text[digits] - '0');
		if (digits == 0 || digits >= text.size() || text[digits] != ')') return std::nullopt;
		return version;
	}

	uint32_t HlslInputId(std::string_view name) {
		uint32_t h = 2166136261u;
		for (char c : name) {
			h = (h ^ static_cast<uint8_t>(c)) * 16777619u;
		}
		return h;
	}

	std::string GenerateInputIdsHlsl() {
		// The geometric names a host binds (GeometricName, Vworld, color0, time, frame) and the space matrices SpaceMatrix asks
		// for. Host-owned providers (br.*) are the host's to name.
		static constexpr const char *kInputs[] = {"Pobject", "Pworld",  "Pmodel",  "Nobject", "Nworld",  "Nmodel", "Tworld", "Bworld",
		                                          "Tworld1", "Tworld2", "Tworld3", "Bworld1", "Bworld2", "Bworld3", "Vworld", "uv0",
		                                          "uv1",     "uv2",     "uv3",     "color0",  "time",    "frame"};
		static constexpr const char *kMatrices[] = {"object", "model"};
		const auto upper = [](std::string_view s) {
			string u(s);
			for (char &c : u) {
				c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
			}
			return u;
		};
		string text = "// Generated by SlabCore GenerateInputIdsHlsl (MaterialCompilerTests checks it; SLAB_WRITE_INPUT_IDS_HLSL=1 rewrites\n"
		              "// it). The ids a program passes to MaterialsHostInput and MaterialsHostSpaceMatrix: FNV-1a 32 of the input name\n"
		              "// (HlslInputId).\n"
		              "#ifndef MATERIALS_INPUT_IDS_HLSLI\n"
		              "#define MATERIALS_INPUT_IDS_HLSLI\n\n";
		for (const char *name : kInputs) {
			text += std::format("#define MATERIALS_PROGRAM_INPUT_{} 0x{:08x}u\n", upper(name), HlslInputId(name));
		}
		for (const char *space : kMatrices) {
			const string name = string("matrix.") + space + "_to_world";
			text += std::format("#define MATERIALS_PROGRAM_MATRIX_{}_TO_WORLD 0x{:08x}u\n", upper(space), HlslInputId(name));
		}
		text += "\n#endif\n";
		return text;
	}

	namespace {

		// Fused branches (Materials_Codegen.md §3 "Conditionals"): a lazy conditional as the first pass emitted it, in the block it
		// sat in (that block's conditional and side; kInvalid at a function's top level), with its condition's text.
		struct LazyPlace {
			NodeId node = kInvalid;
			NodeId block = kInvalid;
			int side = -1;
			string condition;
		};
		// Per generated function, in construction order: its lazy conditionals in emission order.
		using LazyRecord = std::vector<std::vector<LazyPlace>>;

		struct Gen {
			const Program &program;
			const MaterialGraph &g;
			LinkResult link;
			const DerivativePlan &plan;
			GeneratedProgram &out;
			std::map<uint32_t, uint32_t> slotOfLiteral; // material-constant slot holding a literal
			std::map<uint32_t, uint32_t> roleOfLiteral; // file literal -> binding role
			std::map<string, uint32_t> inputSlots;
			std::map<string, uint32_t> matrixSlots;
			std::map<NodeId, uint32_t> sampleIds;
			std::vector<string> includes;
			int unique = 0;
			// Lazy conditionals (Materials_Codegen.md §3 "Conditionals"): every reader (node, input) of each node, and the nodes
			// a material output reads directly.
			std::vector<std::vector<std::pair<NodeId, uint32_t>>> users;
			std::vector<bool> pinned;
			// Per conditional: the nodes only its in1 side reads, then those only its in2 side reads; nothing when it stays a
			// select.
			std::map<NodeId, std::optional<std::array<std::vector<bool>, 2>>> lazy;
			// The first pass records each function's lazy conditionals; the second fuses the siblings that record names.
			LazyRecord *record = nullptr;
			const LazyRecord *previous = nullptr;
			uint32_t functions = 0;

			Gen(const Program &p, const ProviderRegistry &registry, GeneratedProgram &o)
				: program(p), g(p.canonical), link(Link(p.canonical, registry)), plan(p.derivatives), out(o) {
				const ConstantLayout &layout = p.Constants();
				for (uint32_t s = 0; s < layout.slots.size(); ++s) {
					for (uint32_t l : layout.slots[s].literals) {
						slotOfLiteral[l] = s;
					}
				}
				for (uint32_t r = 0; r < p.roles.size(); ++r) {
					for (const RoleUse &u : p.roles[r].uses) {
						if (u.field == RoleUse::Field::File) {
							roleOfLiteral[u.literal] = r;
						}
					}
				}
				std::set<string> streams;
				for (uint32_t d = 0; d < g.externals.size() && d < link.bindings.size(); ++d) {
					for (BindingState s : link.bindings[d].slice) {
						const ProviderRegistration *provider = link.bindings[d].provider.get();
						if (s == BindingState::Deferred ||
							(s == BindingState::Bound && provider && provider->shape == ProviderShape::GeometryStream)) {
							streams.insert(g.externals[d].name);
						}
					}
				}
				out.streams.assign(streams.begin(), streams.end());
				users.resize(g.body.nodes.size());
				pinned.assign(g.body.nodes.size(), false);
				for (NodeId n = 0; n < g.body.nodes.size(); ++n) {
					const auto ins = g.InputsOf(g.body, n);
					for (uint32_t k = 0; k < ins.size(); ++k) {
						if (ins[k].source == InputSource::Connection && ins[k].port.node < g.body.nodes.size()) {
							users[ins[k].port.node].push_back({n, k});
						}
					}
				}
				const auto pin = [&](slab::mg::Port p) {
					if (p.Valid() && p.node < pinned.size()) {
						pinned[p.node] = true;
					}
				};
				pin(g.outputs.surface);
				pin(g.outputs.coverage);
				pin(g.outputs.alphaCutoff);
				pin(g.outputs.displacement);
				pin(g.outputs.occlusion);
				for (const BlendExport &e : g.outputs.blend) {
					pin(e.port);
				}
			}

			void Report(Severity severity, NodeId node, string message) {
				Diagnostic d;
				d.severity = severity;
				d.code = DiagnosticCode::NotImplemented;
				d.node = node;
				if (node != kInvalid && node < g.body.nodes.size()) {
					d.nodeName = g.body.nodes[node].name;
				}
				d.message = std::move(message);
				for (const Diagnostic &e : out.diagnostics) {
					if (e.node == d.node && e.message == d.message) {
						return;
					}
				}
				out.diagnostics.push_back(std::move(d));
			}

			uint32_t Input(const string &name, HlslInputSource source, BaseType type, bool gradient, bool implicit) {
				const string key = std::to_string(static_cast<int>(source)) + "|" + name;
				const auto it = inputSlots.find(key);
				if (it != inputSlots.end()) {
					out.inputs[it->second].gradient = out.inputs[it->second].gradient || gradient;
					out.inputs[it->second].implicit = out.inputs[it->second].implicit && implicit;
					return it->second;
				}
				HlslInput in;
				in.name = name;
				in.source = source;
				in.id = HlslInputId(name);
				in.type = type;
				in.gradient = gradient;
				in.implicit = implicit;
				out.inputs.push_back(in);
				const uint32_t slot = static_cast<uint32_t>(out.inputs.size() - 1);
				inputSlots[key] = slot;
				return slot;
			}

			uint32_t Matrix(const string &name) {
				const auto it = matrixSlots.find(name);
				if (it != matrixSlots.end()) {
					return it->second;
				}
				out.matrices.push_back({name, HlslInputId(name)});
				const uint32_t slot = static_cast<uint32_t>(out.matrices.size() - 1);
				matrixSlots[name] = slot;
				return slot;
			}

			uint32_t Sample(NodeId node, uint32_t role, bool gradients) {
				const auto it = sampleIds.find(node);
				if (it != sampleIds.end()) {
					return it->second;
				}
				out.samples.push_back({node, role, gradients});
				const uint32_t id = static_cast<uint32_t>(out.samples.size() - 1);
				sampleIds[node] = id;
				return id;
			}

			// The nodes only input k of conditional c reads, directly or through other such nodes: a node no material output
			// reads, all of whose readers are c's input k or nodes of the set.
			std::vector<bool> Exclusive(NodeId c, uint32_t k) const {
				std::vector<bool> cone(c, false), only(c, false);
				std::vector<NodeId> stack;
				const slab::mg::Input &side = g.InputsOf(g.body, c)[k];
				if (side.source == InputSource::Connection && side.port.node < c) {
					stack.push_back(side.port.node);
				}
				while (!stack.empty()) {
					const NodeId x = stack.back();
					stack.pop_back();
					if (cone[x]) {
						continue;
					}
					cone[x] = true;
					for (const slab::mg::Input &in : g.InputsOf(g.body, x)) {
						if (in.source == InputSource::Connection && in.port.node < x) {
							stack.push_back(in.port.node);
						}
					}
				}
				for (NodeId x = c; x-- > 0;) {
					if (!cone[x] || pinned[x]) {
						continue;
					}
					bool mine = true;
					for (const auto &[u, input] : users[x]) {
						mine = mine && (u == c ? input == k : (u < c && only[u]));
					}
					only[x] = mine;
				}
				return only;
			}

			// A conditional is emitted as a branch (`[branch] if`) when its node asks for one or when a side alone reads a
			// texture or a custom node: then the unselected side's samples are not taken. Other conditionals stay selects.
			const std::array<std::vector<bool>, 2> *Lazy(NodeId c, const NodeDef &def) {
				const auto it = lazy.find(c);
				if (it != lazy.end()) {
					return it->second ? &*it->second : nullptr;
				}
				std::array<std::vector<bool>, 2> sides{Exclusive(c, def.InputIndex("in1")), Exclusive(c, def.InputIndex("in2"))};
				bool costly = g.body.nodes[c].branch;
				for (const std::vector<bool> &side : sides) {
					for (NodeId x = 0; x < side.size() && !costly; ++x) {
						const Node &node = g.body.nodes[x];
						costly = side[x] &&
							(node.cls == NodeClass::Custom || (node.cls == NodeClass::Value && GetNodeDef(node.def).cls == NodeDefClass::Texture));
					}
				}
				std::optional<std::array<std::vector<bool>, 2>> &entry = lazy[c];
				if (costly) {
					entry = std::move(sides);
				}
				return entry ? &*entry : nullptr;
			}

			void NoteList(const ProviderRegistration &provider, ViewAddressing addressing) {
				for (const HlslList &l : out.lists) {
					if (l.provider == provider.name) {
						return;
					}
				}
				out.lists.push_back({provider.name, provider.record, provider.recordStride, provider.exportName, provider.stateResource, addressing});
			}

			void Include(const string &file) {
				if (!file.empty() && std::find(includes.begin(), includes.end(), file) == includes.end()) {
					includes.push_back(file);
				}
			}

			string Unique(const char *prefix) { return prefix + std::to_string(unique++); }
		};

		// One generated function: values in one slice, emitted on demand in dependency order.
		class Fn {
		  public:
			Fn(Gen &gen, Slice slice, bool weightsOnly) : m_gen(gen), m_g(gen.g), m_slice(slice), m_weightsOnly(weightsOnly), m_index(gen.functions++) {
				if (m_gen.record) {
					m_gen.record->resize(m_index + 1);
				}
				const size_t n = m_g.body.nodes.size();
				m_val.resize(n);
				m_grad.resize(n);
				m_done.assign(n, false);
				m_tree.assign(n, -2);
			}

			string body;

			// The prelude (constant rows) and the body.
			string Text() const {
				string s;
				for (uint32_t r : m_rows) {
					s += std::format("\t\tconst uint4 k{} = MaterialsConstantRow(row, {}u);\n", r, r * 16);
				}
				return s + body;
			}

			void Line(const string &s) { body += "\t\t" + m_indent + s + "\n"; }

			// The value of a port (a variable or an expression).
			string Port(slab::mg::Port p) {
				Emit(p.node);
				return p.output < m_val[p.node].size() ? m_val[p.node][p.output] : string("0");
			}
			// Its gradient along a screen axis; empty when it carries none.
			string Grad(slab::mg::Port p, int axis) {
				Emit(p.node);
				return p.output < m_grad[p.node].size() ? m_grad[p.node][p.output][axis] : string();
			}

			BaseType PortType(slab::mg::Port p) const { return m_g.OutputType(p).base; }

			// --- Inputs ---

			const Input &In(NodeId n, uint32_t k) const { return m_g.InputsOf(m_g.body, n)[k]; }
			BaseType InType(NodeId n, uint32_t k) const {
				const Input &in = In(n, k);
				return in.source == InputSource::Connection ? PortType(in.port) : m_g.literals[in.literal].type;
			}

			// An input's value in its own type.
			string Raw(NodeId n, uint32_t k) {
				const Input &in = In(n, k);
				if (in.source == InputSource::Connection) {
					return Port(in.port);
				}
				const auto slot = m_gen.slotOfLiteral.find(in.literal);
				if (slot != m_gen.slotOfLiteral.end()) {
					const ConstantSlot &s = m_gen.program.Constants().slots[slot->second];
					return SlotRead(s.type, s.offset, [this](uint32_t r) {
						m_rows.insert(r);
						return "k" + std::to_string(r);
					});
				}
				return LiteralText(m_g.literals[in.literal]);
			}
			string RawGrad(NodeId n, uint32_t k, int axis) {
				const Input &in = In(n, k);
				return in.source == InputSource::Connection ? Grad(in.port, axis) : string();
			}

			// A static string input (a file, a space, a mode): the literal, through constant and dot nodes.
			std::optional<string> StaticString(NodeId n, uint32_t k) const {
				const Input &in = In(n, k);
				if (in.source == InputSource::Literal) {
					return m_g.literals[in.literal].s;
				}
				const Node &src = m_g.body.nodes[in.port.node];
				if (src.cls == NodeClass::Value && src.inputCount > 0) {
					const Op op = GetNodeDef(src.def).op;
					if (op == Op::Constant || op == Op::Dot) {
						return StaticString(in.port.node, 0);
					}
				}
				return std::nullopt;
			}
			// The literal index behind a file input (for its role).
			uint32_t FileLiteral(NodeId n, uint32_t k) const {
				const Input &in = In(n, k);
				if (in.source == InputSource::Literal) {
					return in.literal;
				}
				const Node &src = m_g.body.nodes[in.port.node];
				if (src.cls == NodeClass::Value && src.inputCount > 0) {
					const Op op = GetNodeDef(src.def).op;
					if (op == Op::Constant || op == Op::Dot) {
						return FileLiteral(in.port.node, 0);
					}
				}
				return kInvalid;
			}

			// --- Implicit inputs (rules read them: a closure normal's fallback, the tangent frame) ---

			string Implicit(const string &name, const string &fallback) {
				const auto it = m_implicit.find(name);
				if (it != m_implicit.end()) {
					return it->second;
				}
				const uint32_t slot = m_gen.Input(name, HlslInputSource::Host, BaseType::Vector3, false, true);
				const string var = m_gen.Unique("i");
				Line(std::format("float3 {} = {};", var, fallback));
				Line(std::format("{{ float4 q, qx, qy; if (MaterialsHostInput(s, MATERIALS_INPUT_HOST, 0x{:08x}u, {}u, q, qx, qy)) {{ {} = q.xyz; }} }}", HlslInputId(name),
								 slot, var));
				m_implicit[name] = var;
				return var;
			}

			string SpaceMatrix(const string &name) {
				const auto it = m_implicit.find(name);
				if (it != m_implicit.end()) {
					return it->second;
				}
				const uint32_t slot = m_gen.Matrix(name);
				const string var = m_gen.Unique("mtx");
				Line(std::format("const float4x4 {} = MaterialsHostSpaceMatrix(s, 0x{:08x}u, {}u);", var, HlslInputId(name), slot));
				m_implicit[name] = var;
				return var;
			}

			// --- Nodes ---

			void Emit(NodeId n) {
				if (m_done[n]) {
					return;
				}
				m_done[n] = true;
				const Node &node = m_g.body.nodes[n];
				m_val[n].assign(node.outputCount, string("0"));
				m_grad[n].assign(node.outputCount, {string(), string()});
				switch (node.cls) {
				case NodeClass::Value:
					if (IsBrFoldCombineOp(GetNodeDef(node.def).op)) {
						EmitFold(n);
					} else {
						EmitValue(n);
					}
					break;
				case NodeClass::External: EmitExternal(n); break;
				case NodeClass::Custom:
					if (!m_g.customDefs[node.def].IsSurface()) {
						EmitCustom(n); // a custom surface node is a leaf of the surface tree (Tree)
					}
					break;
				case NodeClass::Closure:
				case NodeClass::Mix:
				case NodeClass::Weight:
				case NodeClass::Layer:
				case NodeClass::Extension: break; // surfaces: Tree()
				default: m_gen.Report(Severity::Error, n, std::string("a ") + NodeClassName(node.cls) + " node in a canonical graph"); break;
				}
			}

			BaseType OutType(NodeId n, uint32_t o) const {
				const Node &node = m_g.body.nodes[n];
				return m_g.body.outputTypes[node.firstOutput + o].base;
			}

			// Declares a node's single output.
			void Define(NodeId n, uint32_t o, const string &expr) {
				const BaseType t = OutType(n, o);
				if (!Emitted(t)) {
					return;
				}
				const string var = Var(n, o);
				Line(std::format("const {} {} = {};", HlslType(t), var, expr));
				m_val[n][o] = var;
			}
			string Var(NodeId n, uint32_t o) const {
				return m_g.body.nodes[n].outputCount == 1 ? "v" + std::to_string(n) : "v" + std::to_string(n) + "_" + std::to_string(o);
			}
			string GradVar(NodeId n, uint32_t o, int axis) const { return Var(n, o) + (axis == 0 ? "dx" : "dy"); }
			void DefineGrad(NodeId n, uint32_t o, int axis, const string &expr) {
				const BaseType t = OutType(n, o);
				const string var = GradVar(n, o, axis);
				Line(std::format("const {} {} = {};", HlslType(t), var, expr));
				m_grad[n][o][axis] = var;
			}
			bool Dual(NodeId n) const { return n < m_gen.plan.dual.size() && m_gen.plan.dual[n]; }
			GradientRule Rule(NodeId n) const { return n < m_gen.plan.rules.size() ? m_gen.plan.rules[n] : GradientRule::Zero; }

			// Input k as `type`, with every float input offset by its gradient along `axis` (three-point) when axis >= 0.
			using RawFn = std::function<string(uint32_t)>;
			RawFn Plain(NodeId n) {
				return [this, n](uint32_t k) { return Raw(n, k); };
			}
			RawFn Offset(NodeId n, int axis) {
				return [this, n, axis](uint32_t k) {
					const string v = Raw(n, k);
					const string d = RawGrad(n, k, axis);
					return d.empty() ? v : "(" + v + " + " + d + ")";
				};
			}

			void EmitValue(NodeId n) {
				const Node &node = m_g.body.nodes[n];
				const NodeDef &def = GetNodeDef(node.def);
				if (node.outputCount == 0 || !Emitted(OutType(n, 0))) {
					return; // strings, handles and surfaces are static or structure
				}
				if (def.op == Op::Image) {
					EmitImage(n, def);
					return;
				}
				if (IsBrImageDimsOp(def.op)) {
					EmitImageDims(n, def);
					return;
				}
				if (def.cls == NodeDefClass::Texture) {
					// Not sampled yet (hextiled images, heighttonormal): the default, as the reference does.
					m_gen.Report(Severity::Warning, n, def.node + " is not implemented: its default");
					const uint32_t k = def.InputIndex("default");
					Define(n, 0, k != kInvalid ? Bcast(Raw(n, k), InType(n, k), OutType(n, 0)) : Zero(OutType(n, 0)));
					return;
				}
				if (def.cls != NodeDefClass::Primitive) {
					m_gen.Report(Severity::Error, n, def.name + " is not a primitive");
					return;
				}
				if ((def.op == Op::Ifgreater || def.op == Op::Ifgreatereq || def.op == Op::Ifequal) && def.InputIndex("in1") != kInvalid && !Dual(n)) {
					if (const std::array<std::vector<bool>, 2> *sides = m_gen.Lazy(n, def)) {
						EmitLazy(n, def, *sides);
						return;
					}
				}
				std::vector<string> outs;
				if (!Evaluate(n, def, Plain(n), outs, "")) {
					return;
				}
				for (uint32_t o = 0; o < outs.size() && o < node.outputCount; ++o) {
					Define(n, o, outs[o]);
				}
				if (!Dual(n)) {
					return;
				}
				for (int axis = 0; axis < 2; ++axis) {
					std::vector<string> t;
					if (Rule(n) == GradientRule::Analytic && Tangent(n, def, axis, t)) {
						for (uint32_t o = 0; o < t.size(); ++o) {
							if (IsFloatValued(OutType(n, o))) {
								DefineGrad(n, o, axis, t[o]);
							}
						}
						continue;
					}
					// Three-point: f(x + dx) - f(x).
					std::vector<string> shifted;
					if (!Evaluate(n, def, Offset(n, axis), shifted, axis == 0 ? "px" : "py")) {
						return;
					}
					for (uint32_t o = 0; o < shifted.size() && o < node.outputCount; ++o) {
						const BaseType ot = OutType(n, o);
						if (IsFloatValued(ot)) {
							DefineGrad(n, o, axis, std::format("({}){} - {}", HlslType(ot), shifted[o], m_val[n][o]));
						}
					}
				}
			}

			// The nodes below n that n reads, directly or through others: through its input k alone, or all of them (kInvalid).
			std::vector<bool> Cone(NodeId n, uint32_t k) const {
				std::vector<bool> cone(n, false);
				std::vector<NodeId> stack;
				const auto ins = m_g.InputsOf(m_g.body, n);
				for (uint32_t i = 0; i < ins.size(); ++i) {
					if ((k == kInvalid || i == k) && ins[i].source == InputSource::Connection) {
						stack.push_back(ins[i].port.node);
					}
				}
				while (!stack.empty()) {
					const NodeId x = stack.back();
					stack.pop_back();
					if (x >= n || cone[x]) {
						continue;
					}
					cone[x] = true;
					for (const Input &i : m_g.InputsOf(m_g.body, x)) {
						if (i.source == InputSource::Connection) {
							stack.push_back(i.port.node);
						}
					}
				}
				return cone;
			}

			// What a lazy conditional's sides share with the rest: the nodes they read but do not own, emitted before the branch.
			void EmitShared(NodeId n, const NodeDef &def, const std::array<std::vector<bool>, 2> &sides) {
				const uint32_t ks[2] = {def.InputIndex("in1"), def.InputIndex("in2")};
				for (int side = 0; side < 2; ++side) {
					const std::vector<bool> cone = Cone(n, ks[side]);
					for (NodeId x = 0; x < n; ++x) {
						if (cone[x] && !sides[side][x]) {
							Emit(x);
						}
					}
				}
			}

			// Whether conditionals n and m (the same operator) test the same value: a connected operand is the same port in both.
			// Literal operands are compared by the condition's text.
			bool SameOperands(NodeId n, const NodeDef &nd, NodeId m, const NodeDef &md) const {
				for (const char *name : {"value1", "value2"}) {
					const Input &a = In(n, nd.InputIndex(name)), &b = In(m, md.InputIndex(name));
					const bool ca = a.source == InputSource::Connection, cb = b.source == InputSource::Connection;
					if (ca != cb || (ca && (a.port.node != b.port.node || a.port.output != b.port.output))) {
						return false;
					}
				}
				return true;
			}

			// A lazy conditional (Gen::Lazy): what both sides share is emitted first, then each side's own nodes inside its block.
			// Variables declared in a block stay there: implicit inputs first read in one are forgotten after it.
			// Fused branches: the lazy conditionals the first pass emitted in the same block with the same condition join this one's
			// branch, unless one reads another. Their shared nodes are emitted before the branch too; each side's block assigns every
			// member's value, in order.
			void EmitLazy(NodeId n, const NodeDef &def, const std::array<std::vector<bool>, 2> &sides) {
				const string condition = Condition(n, def, Plain(n));
				if (m_gen.record) {
					(*m_gen.record)[m_index].push_back({n, m_block, m_side, condition});
				}
				EmitShared(n, def, sides);
				struct Member {
					NodeId node;
					const NodeDef *def;
					std::vector<bool> cone;
				};
				std::vector<Member> group{{n, &def, Cone(n, kInvalid)}};
				for (NodeId m : Siblings(n)) {
					const NodeDef &md = GetNodeDef(m_g.body.nodes[m].def);
					if (m_done[m] || md.op != def.op || md.InputIndex("in1") == kInvalid || Dual(m) || !SameOperands(n, def, m, md)) {
						continue;
					}
					const std::array<std::vector<bool>, 2> *ms = m_gen.Lazy(m, md);
					std::vector<bool> cone = Cone(m, kInvalid);
					bool apart = ms != nullptr;
					for (const Member &g : group) {
						apart = apart && !(g.node < cone.size() && cone[g.node]) && !(m < g.cone.size() && g.cone[m]);
					}
					if (!apart || Condition(m, md, Plain(m)) != condition) {
						continue;
					}
					m_done[m] = true;
					m_val[m].assign(m_g.body.nodes[m].outputCount, string("0"));
					m_grad[m].assign(m_g.body.nodes[m].outputCount, {string(), string()});
					m_alias[m] = n;
					EmitShared(m, md, *ms);
					group.push_back({m, &md, std::move(cone)});
				}
				for (const Member &g : group) {
					Line(std::format("{} {};", HlslType(OutType(g.node, 0)), Var(g.node, 0)));
				}
				Line(std::format("[branch] if ({})", condition));
				const NodeId block = m_block;
				const int blockSide = m_side;
				for (int side = 0; side < 2; ++side) {
					if (side == 1) {
						Line("else");
					}
					Line("{");
					const std::map<string, string> implicit = m_implicit;
					m_indent += "\t";
					m_block = n;
					m_side = side;
					for (const Member &g : group) {
						const uint32_t k = g.def->InputIndex(side == 0 ? "in1" : "in2");
						Line(std::format("{} = {};", Var(g.node, 0), Bcast(Raw(g.node, k), InType(g.node, k), OutType(g.node, 0))));
					}
					m_block = block;
					m_side = blockSide;
					m_indent.pop_back();
					m_implicit = implicit;
					Line("}");
				}
				for (const Member &g : group) {
					m_val[g.node][0] = Var(g.node, 0);
				}
			}

			// The lazy conditionals the first pass emitted beside n (in the block now open, after fusion) that are not emitted yet,
			// in node order: a conditional comes before those that read it.
			std::vector<NodeId> Siblings(NodeId n) const {
				std::vector<NodeId> out;
				if (!m_gen.previous || m_index >= m_gen.previous->size()) {
					return out;
				}
				for (const LazyPlace &p : (*m_gen.previous)[m_index]) {
					const auto alias = m_alias.find(p.block);
					const NodeId block = alias != m_alias.end() ? alias->second : p.block;
					if (p.node != n && !m_done[p.node] && block == m_block && p.side == m_side) {
						out.push_back(p.node);
					}
				}
				std::sort(out.begin(), out.end());
				return out;
			}

			// A primitive's outputs from its inputs (raw(k): input k in its own type). Statements (calls) go to the body; the
			// results are expressions. suffix names the call temporaries of a three-point evaluation.
			bool Evaluate(NodeId n, const NodeDef &def, const RawFn &raw, std::vector<string> &outs, const string &suffix) {
				const BaseType T = OutType(n, 0);
				const ImportedFunction *imported = FindImportedFunction(def.name);
				if (imported && !imported->referenceF64) {
					return CallImported(n, def, *imported, raw, outs, suffix);
				}
				const auto in = [&](const char *name) {
					const uint32_t k = def.InputIndex(name);
					if (k == kInvalid) {
						throw std::invalid_argument(def.name + ": no input " + name);
					}
					return k;
				};
				const auto C = [&](const char *name, BaseType as) {
					const uint32_t k = in(name);
					return Bcast(raw(k), InType(n, k), as);
				};
				const auto A = [&](const char *name) { return C(name, T); };
				const auto S = [&](const char *name) { return C(name, BaseType::Float); };
				const string t = HlslType(T);
				string r;
				switch (def.op) {
				case Op::Constant: r = A("value"); break;
				case Op::Dot: r = A("in"); break;
				case Op::Absval: r = "abs(" + A("in") + ")"; break;
				case Op::Ceil:
				case Op::Floor:
				case Op::Round: {
					const char *f = def.op == Op::Ceil ? "ceil" : def.op == Op::Floor ? "floor" : "round";
					if (T == BaseType::Integer) {
						r = std::format("MaterialsToInt({}({}))", f, S("in"));
					} else {
						r = std::format("{}({})", f, A("in"));
					}
					break;
				}
				case Op::Fract: r = "MaterialsFract(" + A("in") + ")"; break;
				case Op::Sign: r = "MaterialsSign(" + A("in") + ")"; break;
				case Op::Sin: r = "sin(" + A("in") + ")"; break;
				case Op::Cos: r = "cos(" + A("in") + ")"; break;
				case Op::Tan: r = "tan(" + A("in") + ")"; break;
				case Op::Asin: r = "MaterialsAsin(" + A("in") + ")"; break;
				case Op::Acos: r = "MaterialsAcos(" + A("in") + ")"; break;
				case Op::Exp: r = "exp(" + A("in") + ")"; break;
				case Op::Ln: r = "MaterialsLn(" + A("in") + ")"; break;
				case Op::Sqrt: r = "MaterialsSqrt(" + A("in") + ")"; break;
				case Op::Atan2: r = std::format("MaterialsAtan2({}, {})", A("iny"), A("inx")); break;
				case Op::Add:
				case Op::Subtract:
				case Op::Multiply:
				case Op::Divide: {
					const uint32_t ka = in("in1"), kb = in("in2");
					const BaseType tb = InType(n, kb);
					if (T == BaseType::Integer) {
						const string a = C("in1", T), b = C("in2", T);
						r = def.op == Op::Add ? "(" + a + " + " + b + ")" : def.op == Op::Subtract ? "(" + a + " - " + b + ")"
							: def.op == Op::Multiply						 ? "(" + a + " * " + b + ")"
																			 : "MaterialsDivide(" + a + ", " + b + ")";
						break;
					}
					if (IsMatrix(T) && IsMatrix(tb) && (def.op == Op::Multiply || def.op == Op::Divide)) {
						r = def.op == Op::Multiply ? std::format("mul({}, {})", raw(ka), raw(kb)) : std::format("mul({}, MaterialsInverse({}))", raw(ka), raw(kb));
						break;
					}
					const string a = IsMatrix(T) ? raw(ka) : A("in1");
					const string b = IsMatrix(T) ? raw(kb) : A("in2");
					switch (def.op) {
					case Op::Add: r = "(" + a + " + " + b + ")"; break;
					case Op::Subtract: r = "(" + a + " - " + b + ")"; break;
					case Op::Multiply: r = "(" + a + " * " + b + ")"; break;
					default: r = IsMatrix(T) ? "(" + a + " / " + b + ")" : "MaterialsDivide(" + a + ", " + b + ")"; break;
					}
					break;
				}
				case Op::Modulo: r = std::format("MaterialsModulo({}, {})", A("in1"), A("in2")); break;
				case Op::Power: r = std::format("MaterialsPower({}, {})", A("in1"), A("in2")); break;
				case Op::Min: r = std::format("MaterialsMin({}, {})", A("in1"), A("in2")); break;
				case Op::Max: r = std::format("MaterialsMax({}, {})", A("in1"), A("in2")); break;
				case Op::Invert: r = std::format("({} - {})", A("amount"), A("in")); break;
				case Op::Clamp: r = std::format("MaterialsClamp({}, {}, {})", A("in"), A("low"), A("high")); break;
				case Op::Smoothstep: r = std::format("MaterialsSmoothstep({}, {}, {})", A("in"), A("low"), A("high")); break;
				case Op::Remap: r = std::format("MaterialsRemap({}, {}, {}, {}, {})", A("in"), A("inlow"), A("inhigh"), A("outlow"), A("outhigh")); break;
				case Op::Mix: r = std::format("({} * (1.0f - {}) + {} * {})", A("bg"), A("mix"), A("fg"), A("mix")); break;
				case Op::Dotproduct: {
					const uint32_t ka = in("in1");
					const BaseType ta = InType(n, ka);
					r = std::format("dot({}, {})", raw(ka), C("in2", ta));
					break;
				}
				case Op::Crossproduct: r = std::format("cross({}, {})", C("in1", BaseType::Vector3), C("in2", BaseType::Vector3)); break;
				case Op::Magnitude: {
					const uint32_t k = in("in");
					r = std::format("MaterialsMagnitude({})", raw(k));
					break;
				}
				case Op::Normalize: r = "MaterialsNormalize(" + A("in") + ")"; break;
				case Op::Combine2:
				case Op::Combine3:
				case Op::Combine4: {
					r = t + "(";
					for (uint32_t k = 0; k < def.inputs.size(); ++k) {
						const BaseType tk = InType(n, k);
						r += (k ? ", " : "") + (IsFloatValued(tk) ? raw(k) : Bcast(raw(k), tk, BaseType::Float));
					}
					r += ")";
					break;
				}
				case Op::Extract: {
					const uint32_t k = in("in");
					const BaseType tk = InType(n, k);
					const uint32_t count = FloatComponents(tk);
					const string idx = C("index", BaseType::Integer);
					if (IsMatrix(tk)) {
						// A matrix gives its row (the generated float3x3/float4x4 is built from MaterialX's rows).
						const uint32_t rows = tk == BaseType::Matrix33 ? 3u : 4u;
						r = std::format("(({} >= 0 && {} < {}) ? {}[clamp({}, 0, {})] : 0.0f)", idx, idx, rows, raw(k), idx, rows - 1);
					} else if (count <= 1) {
						r = std::format("({} == 0 ? {} : 0.0f)", idx, Bcast(raw(k), tk, BaseType::Float));
					} else {
						r = std::format("(({} >= 0 && {} < {}) ? {}[clamp({}, 0, {})] : 0.0f)", idx, idx, count, raw(k), idx, count - 1);
					}
					break;
				}
				case Op::Convert: {
					const uint32_t k = in("in");
					const BaseType from = InType(n, k);
					const string v = raw(k);
					if (T == BaseType::Boolean) {
						r = "(" + Bcast(v, from, BaseType::Float) + " != 0.0f)";
					} else if (T == BaseType::Integer) {
						r = from == BaseType::Boolean ? "(" + v + " ? 1 : 0)" : "MaterialsToInt(" + Bcast(v, from, BaseType::Float) + ")";
					} else if (FloatComponents(from) <= 1) {
						r = Bcast(v, from, T);
					} else {
						const uint32_t m = FloatComponents(from), cnt = FloatComponents(T);
						r = t + "(";
						for (uint32_t c = 0; c < cnt; ++c) {
							r += (c ? ", " : "") + (c < m ? "(" + v + ")." + kSwizzle[c] : (c == 3 ? string("1.0f") : string("0.0f")));
						}
						r += ")";
					}
					break;
				}
				case Op::And: r = std::format("({} && {})", C("in1", BaseType::Boolean), C("in2", BaseType::Boolean)); break;
				case Op::Or: r = std::format("({} || {})", C("in1", BaseType::Boolean), C("in2", BaseType::Boolean)); break;
				case Op::Not: r = std::format("(!{})", C("in", BaseType::Boolean)); break;
				case Op::Ifgreater:
				case Op::Ifgreatereq:
				case Op::Ifequal: {
					const string c = Condition(n, def, raw);
					r = def.InputIndex("in1") != kInvalid ? std::format("({} ? {} : {})", c, A("in1"), A("in2")) : c;
					break;
				}
				case Op::Creatematrix: {
					const uint32_t size = T == BaseType::Matrix44 ? 4 : 3;
					const char *names[] = {"in1", "in2", "in3", "in4"};
					r = t + "(";
					for (uint32_t row = 0; row < size; ++row) {
						const uint32_t k = def.InputIndex(names[row]);
						for (uint32_t c = 0; c < size; ++c) {
							string e;
							if (k == kInvalid) {
								e = "0.0f";
							} else {
								const uint32_t m = FloatComponents(InType(n, k));
								e = c < m ? "(" + raw(k) + ")." + kSwizzle[c] : (c == 3 && row == 3 ? string("1.0f") : string("0.0f"));
							}
							r += (row || c ? ", " : "") + e;
						}
					}
					r += ")";
					break;
				}
				case Op::Transpose: r = "transpose(" + raw(in("in")) + ")"; break;
				case Op::Determinant: r = "determinant(" + raw(in("in")) + ")"; break;
				case Op::Invertmatrix: r = "MaterialsInverse(" + raw(in("in")) + ")"; break;
				case Op::Transformmatrix: {
					const uint32_t kv = in("in"), km = in("mat");
					const BaseType tv = InType(n, kv), tm = InType(n, km);
					const uint32_t size = tm == BaseType::Matrix44 ? 4 : 3;
					const uint32_t len = FloatComponents(tv);
					string v = raw(kv);
					if (len < size) {
						string pad;
						for (uint32_t c = len; c < size; ++c) {
							pad += ", 1.0f";
						}
						v = std::format("float{}({}{})", size, v, pad);
					}
					r = std::format("mul({}, {})", v, raw(km));
					const uint32_t outN = FloatComponents(T);
					if (outN < size) {
						r = "(" + r + ")." + string(kSwizzle, outN);
					}
					break;
				}
				case Op::Transformpoint:
				case Op::Transformvector:
				case Op::Transformnormal: r = Transform(n, def, raw); break;
				case Op::Plus:
				case Op::Minus:
				case Op::Difference:
				case Op::Screen: {
					const string F = A("fg"), B = A("bg"), M = A("mix");
					string blend;
					switch (def.op) {
					case Op::Plus: blend = "(" + B + " + " + F + ")"; break;
					case Op::Minus: blend = "(" + B + " - " + F + ")"; break;
					case Op::Difference: blend = "abs(" + B + " - " + F + ")"; break;
					default: blend = "(1.0f - (1.0f - " + F + ") * (1.0f - " + B + "))"; break;
					}
					r = std::format("({} * {} + (1.0f - {}) * {})", M, blend, M, B);
					break;
				}
				case Op::Over:
				case Op::In:
				case Op::Out:
				case Op::Mask:
				case Op::Matte: {
					const string F = C("fg", BaseType::Vector4), B = C("bg", BaseType::Vector4), M = S("mix");
					string blend;
					switch (def.op) {
					case Op::Over: blend = std::format("({} + {} * (1.0f - ({}).w))", F, B, F); break;
					case Op::In: blend = std::format("({} * ({}).w)", F, B); break;
					case Op::Out: blend = std::format("({} * (1.0f - ({}).w))", F, B); break;
					case Op::Mask: blend = std::format("({} * ({}).w)", B, F); break;
					default:
						blend = std::format("float4(({0}).xyz * ({0}).w + ({1}).xyz * (1.0f - ({0}).w), ({0}).w + ({1}).w * (1.0f - ({0}).w))", F, B);
						break;
					}
					r = Bcast(std::format("({} * {} + {} * (1.0f - {}))", blend, M, B, M), BaseType::Vector4, T);
					break;
				}
				case Op::Inside: r = std::format("({} * {})", A("in"), A("mask")); break;
				case Op::Outside: r = std::format("({} * (1.0f - {}))", A("in"), A("mask")); break;
				default:
					m_gen.Report(Severity::Error, n, "the HLSL backend does not emit " + def.name);
					return false;
				}
				outs = {r};
				return true;
			}

			string Condition(NodeId n, const NodeDef &def, const RawFn &raw) {
				const uint32_t ka = def.InputIndex("value1"), kb = def.InputIndex("value2");
				const BaseType ta = InType(n, ka), tb = InType(n, kb);
				if (def.op == Op::Ifequal) {
					if (ta == BaseType::Boolean) {
						return std::format("({} == {})", raw(ka), Bcast(raw(kb), tb, ta));
					}
					if (VectorSize(ta) > 1) {
						return std::format("all({} == {})", raw(ka), Bcast(raw(kb), tb, ta));
					}
					return std::format("({} == {})", Bcast(raw(ka), ta, BaseType::Float), Bcast(raw(kb), tb, BaseType::Float));
				}
				return std::format("({} {} {})", Bcast(raw(ka), ta, BaseType::Float), def.op == Op::Ifgreater ? ">" : ">=", Bcast(raw(kb), tb, BaseType::Float));
			}

			// The reference's ToWorld / FromWorld (MaterialReference.cpp).
			string Transform(NodeId n, const NodeDef &def, const RawFn &raw) {
				const uint32_t kv = def.InputIndex("in");
				const std::optional<string> fromName = StaticString(n, def.InputIndex("fromspace"));
				const std::optional<string> toName = StaticString(n, def.InputIndex("tospace"));
				const std::optional<Space> from = fromName ? ParseSpace(*fromName) : std::nullopt;
				const std::optional<Space> to = toName ? ParseSpace(*toName) : std::nullopt;
				const BaseType T = OutType(n, 0);
				string v = Bcast(raw(kv), InType(n, kv), BaseType::Vector3);
				if (!from || !to) {
					m_gen.Report(Severity::Error, n, "a transform with a space that is not static or not known");
					return Zero(T);
				}
				const int kind = def.op == Op::Transformpoint ? 0 : def.op == Op::Transformvector ? 1 : 2;
				if (*from != *to) {
					const auto frame = [&](const char *name, const char *fallback) { return Implicit(name, fallback); };
					switch (*from) {
					case Space::Tangent:
						v = std::format("({} * ({}).x + {} * ({}).y + {} * ({}).z)", frame("Tworld", "float3(1.0f, 0.0f, 0.0f)"), v,
										frame("Bworld", "float3(0.0f, 1.0f, 0.0f)"), v, frame("Nworld", "float3(0.0f, 0.0f, 1.0f)"), v);
						break;
					case Space::Object:
					case Space::Model: {
						const string m = SpaceMatrix(string("matrix.") + SpaceName(*from) + "_to_world");
						if (kind == 2) {
							v = std::format("mul(float4({}, 0.0f), transpose(MaterialsInverse({}))).xyz", v, m);
						} else {
							v = std::format("mul(float4({}, {}), {}).xyz", v, kind == 0 ? "1.0f" : "0.0f", m);
						}
						break;
					}
					default: break;
					}
					switch (*to) {
					case Space::Tangent: {
						const string tv = m_gen.Unique("tv");
						Line(std::format("const float3 {} = {};", tv, v));
						v = std::format("float3(dot({0}, {1}), dot({0}, {2}), dot({0}, {3}))", tv, frame("Tworld", "float3(1.0f, 0.0f, 0.0f)"),
										frame("Bworld", "float3(0.0f, 1.0f, 0.0f)"), frame("Nworld", "float3(0.0f, 0.0f, 1.0f)"));
						break;
					}
					case Space::Object:
					case Space::Model: {
						const string m = SpaceMatrix(string("matrix.") + SpaceName(*to) + "_to_world");
						if (kind == 2) {
							v = std::format("mul(float4({}, 0.0f), transpose({})).xyz", v, m);
						} else {
							v = std::format("mul(float4({}, {}), MaterialsInverse({})).xyz", v, kind == 0 ? "1.0f" : "0.0f", m);
						}
						break;
					}
					default: break;
					}
				}
				if (kind == 2) {
					v = "MaterialsNormalizeOrKeep(" + v + ")";
				}
				return Bcast(v, BaseType::Vector3, T);
			}

			bool CallImported(NodeId n, const NodeDef &def, const ImportedFunction &f, const RawFn &raw, std::vector<string> &outs, const string &suffix) {
				std::vector<string> args;
				std::vector<string> temps(def.outputs.size());
				string pendingGradInput;
				uint32_t pendingInput = kInvalid;
				const auto importedType = [](ImportedType t) {
					switch (t) {
					case ImportedType::Float: return BaseType::Float;
					case ImportedType::Integer: return BaseType::Integer;
					case ImportedType::Boolean: return BaseType::Boolean;
					case ImportedType::Vector2: return BaseType::Vector2;
					case ImportedType::Vector3: return BaseType::Vector3;
					case ImportedType::Vector4: return BaseType::Vector4;
					case ImportedType::Matrix33: return BaseType::Matrix33;
					case ImportedType::Matrix44: return BaseType::Matrix44;
					}
					return BaseType::Float;
				};
				for (const ImportedParam &p : ImportedParams(f)) {
					const BaseType pt = importedType(p.type);
					switch (p.role) {
					case ImportedRole::Input: {
						const uint32_t k = def.InputIndex(p.port);
						if (k == kInvalid) {
							m_gen.Report(Severity::Error, n, def.name + ": the imported function's input " + string(p.port) + " is not the definition's");
							return false;
						}
						args.push_back(Bcast(raw(k), InType(n, k), pt));
						pendingInput = k;
						break;
					}
					case ImportedRole::GradientX:
					case ImportedRole::GradientY: {
						const string d = pendingInput != kInvalid ? RawGrad(n, pendingInput, p.role == ImportedRole::GradientX ? 0 : 1) : string();
						args.push_back(d.empty() ? Zero(pt) : Bcast(d, InType(n, pendingInput), pt));
						break;
					}
					case ImportedRole::Output: {
						const uint32_t o = def.OutputIndex(p.port);
						const string tmp = std::format("o{}{}_{}", n, suffix, o);
						Line(std::format("{} {};", HlslType(pt), tmp));
						args.push_back(tmp);
						if (o < temps.size()) {
							temps[o] = Bcast(tmp, pt, def.outputs[o].type);
						}
						break;
					}
					}
				}
				string call = string(f.function) + "(";
				for (size_t i = 0; i < args.size(); ++i) {
					call += (i ? ", " : "") + args[i];
				}
				Line(call + ");");
				outs = temps;
				return true;
			}

			// The hand rules (MaterialDerivatives.cpp Tangent) for the primitives UV and position chains use; false: three-point.
			bool Tangent(NodeId n, const NodeDef &def, int axis, std::vector<string> &out) {
				const BaseType T = OutType(n, 0);
				if (!IsFloatVector(T)) {
					return false;
				}
				const auto idx = [&](const char *name) { return def.InputIndex(name); };
				const auto V = [&](const char *name, BaseType as) { return Bcast(Raw(n, idx(name)), InType(n, idx(name)), as); };
				const auto D = [&](const char *name, BaseType as) {
					const uint32_t k = idx(name);
					const string d = RawGrad(n, k, axis);
					return d.empty() ? Zero(as) : Bcast(d, InType(n, k), as);
				};
				const bool imported = [&] {
					const ImportedFunction *f = FindImportedFunction(def.name);
					return f && !f->referenceF64;
				}();
				if (imported) {
					return false;
				}
				string r;
				switch (def.op) {
				case Op::Constant: r = D("value", T); break;
				case Op::Dot: r = D("in", T); break;
				case Op::Add: r = "(" + D("in1", T) + " + " + D("in2", T) + ")"; break;
				case Op::Subtract: r = "(" + D("in1", T) + " - " + D("in2", T) + ")"; break;
				case Op::Multiply: r = std::format("({} * {} + {} * {})", D("in1", T), V("in2", T), V("in1", T), D("in2", T)); break;
				case Op::Divide:
					r = std::format("MaterialsDivide({} * {} - {} * {}, {} * {})", D("in1", T), V("in2", T), V("in1", T), D("in2", T), V("in2", T), V("in2", T));
					break;
				case Op::Mix:
					r = std::format("({} * (1.0f - {}) + {} * {} + ({} - {}) * {})", D("bg", T), V("mix", T), D("fg", T), V("mix", T), V("fg", T), V("bg", T),
									D("mix", T));
					break;
				case Op::Invert: r = "(" + D("amount", T) + " - " + D("in", T) + ")"; break;
				case Op::Absval: r = std::format("(MaterialsSign({}) * {})", V("in", T), D("in", T)); break;
				case Op::Sin: r = std::format("(cos({}) * {})", V("in", T), D("in", T)); break;
				case Op::Cos: r = std::format("(-sin({}) * {})", V("in", T), D("in", T)); break;
				case Op::Fract: r = D("in", T); break;
				case Op::Min:
				case Op::Max:
					r = std::format("select({} {} {}, {}, {})", V("in2", T), def.op == Op::Min ? "<" : ">", V("in1", T), D("in2", T), D("in1", T));
					break;
				case Op::Clamp: {
					const string x = V("in", T), lo = V("low", T), hi = V("high", T);
					const string m = std::format("select({} < {}, {}, {})", x, lo, lo, x);
					const string dm = std::format("select({} < {}, {}, {})", x, lo, D("low", T), D("in", T));
					r = std::format("select({} < {}, {}, {})", hi, m, D("high", T), dm);
					break;
				}
				case Op::Dotproduct: {
					const BaseType ta = InType(n, idx("in1"));
					r = std::format("(dot({}, {}) + dot({}, {}))", D("in1", ta), V("in2", ta), V("in1", ta), D("in2", ta));
					break;
				}
				case Op::Combine2:
				case Op::Combine3:
				case Op::Combine4: {
					r = string(HlslType(T)) + "(";
					for (uint32_t k = 0; k < def.inputs.size(); ++k) {
						const BaseType tk = InType(n, k);
						const string d = RawGrad(n, k, axis);
						const BaseType as = IsFloatValued(tk) ? tk : BaseType::Float;
						r += (k ? ", " : "") + (d.empty() ? Zero(as) : d);
					}
					r += ")";
					break;
				}
				case Op::Extract: {
					const uint32_t k = idx("in");
					const BaseType tk = InType(n, k);
					const uint32_t count = FloatComponents(tk);
					const string d = RawGrad(n, k, axis);
					const string i = Bcast(Raw(n, idx("index")), InType(n, idx("index")), BaseType::Integer);
					if (d.empty()) {
						r = "0.0f";
					} else if (IsMatrix(tk)) {
						const uint32_t rows = tk == BaseType::Matrix33 ? 3u : 4u;
						r = std::format("(({} >= 0 && {} < {}) ? {}[clamp({}, 0, {})] : 0.0f)", i, i, rows, d, i, rows - 1);
					} else if (count <= 1) {
						r = std::format("({} == 0 ? {} : 0.0f)", i, d);
					} else {
						r = std::format("(({} >= 0 && {} < {}) ? {}[clamp({}, 0, {})] : 0.0f)", i, i, count, d, i, count - 1);
					}
					break;
				}
				case Op::Convert: {
					const uint32_t k = idx("in");
					const BaseType from = InType(n, k);
					const string d = RawGrad(n, k, axis);
					if (d.empty() || !IsFloatValued(from)) {
						r = Zero(T);
					} else {
						r = Bcast(d, from, T); // padding components are constants: zero gradient
					}
					break;
				}
				case Op::Ifgreater:
				case Op::Ifgreatereq:
				case Op::Ifequal: {
					if (idx("in1") == kInvalid) {
						return false;
					}
					r = std::format("({} ? {} : {})", Condition(n, def, Plain(n)), D("in1", T), D("in2", T));
					break;
				}
				default: return false;
				}
				out = {r};
				return true;
			}

			void EmitImage(NodeId n, const NodeDef &def) {
				const Node &node = m_g.body.nodes[n];
				const BaseType T = OutType(n, 0);
				const uint32_t kFile = def.InputIndex("file"), kDefault = def.InputIndex("default"), kUv = def.InputIndex("texcoord");
				const string fallback = Bcast(Raw(n, kDefault), InType(n, kDefault), T);
				if (const std::optional<string> h = DataHandle(n, kFile)) {
					EmitDataImage(n, *h, fallback, kUv, T);
					return;
				}
				const uint32_t literal = FileLiteral(n, kFile);
				const auto role = m_gen.roleOfLiteral.find(literal);
				if (literal == kInvalid || role == m_gen.roleOfLiteral.end()) {
					m_gen.Report(Severity::Warning, n, "an image without a binding role: its default");
					Define(n, 0, fallback);
					return;
				}
				const string uv = Bcast(Raw(n, kUv), InType(n, kUv), BaseType::Vector2);
				const string dx = RawGrad(n, kUv, 0), dy = RawGrad(n, kUv, 1);
				const uint32_t id = m_gen.Sample(n, role->second, !dx.empty());
				const string v = Var(n, 0);
				const string t = "t" + std::to_string(n), e = "e" + std::to_string(n), x = "x" + std::to_string(n);
				Line(std::format("const float2 {} = {};", t, uv));
				Line(std::format("const MaterialBindingSpanEntry {} = MaterialsRoleEntry(row, {}u);", e, role->second));
				Line(std::format("{} {} = {};", HlslType(T), v, fallback));
				Line(std::format("if (!MaterialsRoleOutside({}, {}))", e, t));
				Line("{");
				const string gx = dx.empty() ? "0.0f.xx" : std::format("float2(({0}).x, -({0}).y)", dx);
				const string gy = dy.empty() ? "0.0f.xx" : std::format("float2(({0}).x, -({0}).y)", dy);
				Line(std::format("\tconst float4 {} = MaterialsHostSampleRole(s, {}, {}u, {}u, float2({}.x, 1.0f - {}.y), {}, {});", x, e, role->second, id, t, t, gx, gy));
				if (node.colorSpace == ColorSpace::SrgbRec709 && IsColorType(T)) {
					// An sRGB view decodes in the hardware, before filtering (language reference §2); the span says which.
					Line(std::format("\t{} = ({}.packedRole & MATERIALS_SPAN_SRGB_VIEW) != 0u ? {} : {};", v, e, FromFloat4(x, T),
						DecodeColor(FromFloat4(x, T), T, node.colorSpace)));
				} else {
					Line(std::format("\t{} = {};", v, DecodeColor(FromFloat4(x, T), T, node.colorSpace)));
				}
				Line("}");
				m_val[n][0] = v;
			}

			// brlib's image nodes beyond 2D: br_image2darray, br_image3d and br_imagecube sample a handle from data through the
			// module's materialTextureDims.hlsli (no host function: these textures are resident and report no streaming feedback),
			// with the coordinate's gradients. MaterialX's v points up, D3D's down: texcoord's v is flipped, as image's; a cube's
			// direction is passed as it is. A file input that is not a handle from data has no texture: the node reads its default.
			void EmitImageDims(NodeId n, const NodeDef &def) {
				const Node &node = m_g.body.nodes[n];
				const BaseType T = OutType(n, 0);
				const bool cube = def.op == Op::BrImageCube;
				const uint32_t kFile = def.InputIndex("file"), kDefault = def.InputIndex("default");
				const uint32_t kCoord = def.InputIndex(cube ? "direction" : "texcoord");
				const string fallback = Bcast(Raw(n, kDefault), InType(n, kDefault), T);
				const std::optional<string> handle = DataHandle(n, kFile);
				if (!handle) {
					m_gen.Report(Severity::Warning, n, def.node + ": the file is not a texture handle from data (a record list's field): its default");
					Define(n, 0, fallback);
					return;
				}
				m_gen.Include("MaterialsShaders/include/materialTextureDims.hlsli");
				const BaseType C = def.op == Op::BrImage2dArray ? BaseType::Vector2 : BaseType::Vector3;
				const string coord = Bcast(Raw(n, kCoord), InType(n, kCoord), C);
				const string dx = RawGrad(n, kCoord, 0), dy = RawGrad(n, kCoord, 1);
				const string v = Var(n, 0);
				const string t = "t" + std::to_string(n), x = "x" + std::to_string(n);
				const string zero = C == BaseType::Vector2 ? "0.0f.xx" : "0.0f.xxx";
				// The D3D coordinate and its gradients: v flipped (not a cube's direction).
				const auto d3d = [&](const string &e, bool gradient) {
					if (cube) {
						return e;
					}
					const string y = gradient ? std::format("-({}).y", e) : std::format("1.0f - ({}).y", e);
					return C == BaseType::Vector2 ? std::format("float2(({0}).x, {1})", e, y) : std::format("float3(({0}).x, {1}, ({0}).z)", e, y);
				};
				const string gx = dx.empty() ? zero : d3d(Bcast(dx, InType(n, kCoord), C), true);
				const string gy = dy.empty() ? zero : d3d(Bcast(dy, InType(n, kCoord), C), true);
				Line(std::format("const {} {} = {};", HlslType(C), t, coord));
				Line(std::format("{} {} = {};", HlslType(T), v, fallback));
				string sample;
				if (def.op == Op::BrImage2dArray) {
					const uint32_t kLayer = def.InputIndex("layer");
					const string layer = Bcast(Raw(n, kLayer), InType(n, kLayer), BaseType::Integer);
					Line(std::format("if (MaterialsTextureValid({}) && !MaterialsRoleOutside({}.entry, {}))", *handle, *handle, t));
					sample = std::format("MaterialsSampleTexture2DArray({}, {}, {}, {}, {})", *handle, d3d(t, false), layer, gx, gy);
				} else {
					Line(std::format("if (MaterialsTextureValid({}))", *handle));
					sample = std::format("MaterialsSampleTexture{}({}, {}, {}, {})", cube ? "Cube" : "3D", *handle, d3d(t, false), gx, gy);
				}
				Line("{");
				Line(std::format("\tconst float4 {} = {};", x, sample));
				if (node.colorSpace == ColorSpace::SrgbRec709 && IsColorType(T)) {
					Line(std::format("\t{} = ({}.entry.packedRole & MATERIALS_SPAN_SRGB_VIEW) != 0u ? {} : {};", v, *handle, FromFloat4(x, T),
									 DecodeColor(FromFloat4(x, T), T, node.colorSpace)));
				} else {
					Line(std::format("\t{} = {};", v, DecodeColor(FromFloat4(x, T), T, node.colorSpace)));
				}
				Line("}");
				m_val[n][0] = v;
			}

			// An image of a texture handle from data (OP9.2, LS3): sampled where the handle names a texture, through the host's
			// MaterialsHostSampleRole with role MATERIALS_ROLE_DATA (the host indexes it non-uniformly and reports its streaming demand
			// per texture). The handle's packed bits carry the constant address modes and the sRGB view as a span entry's do.
			void EmitDataImage(NodeId n, const string &handle, const string &fallback, uint32_t kUv, BaseType T) {
				const Node &node = m_g.body.nodes[n];
				const string uv = Bcast(Raw(n, kUv), InType(n, kUv), BaseType::Vector2);
				const string dx = RawGrad(n, kUv, 0), dy = RawGrad(n, kUv, 1);
				const uint32_t id = m_gen.Sample(n, kInvalid, !dx.empty());
				m_gen.out.samples[id].data = true;
				const string v = Var(n, 0);
				const string t = "t" + std::to_string(n), x = "x" + std::to_string(n);
				Line(std::format("const float2 {} = {};", t, uv));
				Line(std::format("{} {} = {};", HlslType(T), v, fallback));
				Line(std::format("if (MaterialsTextureValid({}) && !MaterialsRoleOutside({}.entry, {}))", handle, handle, t));
				Line("{");
				const string gx = dx.empty() ? "0.0f.xx" : std::format("float2(({0}).x, -({0}).y)", dx);
				const string gy = dy.empty() ? "0.0f.xx" : std::format("float2(({0}).x, -({0}).y)", dy);
				Line(std::format("\tconst float4 {} = MaterialsHostSampleRole(s, {}.entry, {}.role, {}u, float2({}.x, 1.0f - {}.y), {}, {});", x, handle, handle, id, t,
								 t, gx, gy));
				if (node.colorSpace == ColorSpace::SrgbRec709 && IsColorType(T)) {
					Line(std::format("\t{} = ({}.entry.packedRole & MATERIALS_SPAN_SRGB_VIEW) != 0u ? {} : {};", v, handle, FromFloat4(x, T),
									 DecodeColor(FromFloat4(x, T), T, node.colorSpace)));
				} else {
					Line(std::format("\t{} = {};", v, DecodeColor(FromFloat4(x, T), T, node.colorSpace)));
				}
				Line("}");
				m_val[n][0] = v;
			}

			// The default of an external value: its node's `default` input, else the declaration's fallback.
			string ExternalDefault(NodeId n, BaseType T, std::array<string, 2> &grads) {
				const NodeDef &def = GetNodeDef(m_g.body.nodes[n].def);
				const uint32_t k = def.InputIndex("default");
				if (k != kInvalid) {
					for (int axis = 0; axis < 2; ++axis) {
						const string d = RawGrad(n, k, axis);
						grads[axis] = d.empty() ? string() : Bcast(d, InType(n, k), T);
					}
					return Bcast(Raw(n, k), InType(n, k), T);
				}
				const ExternalDecl &decl = m_g.externals[m_g.body.nodes[n].external];
				return Bcast(LiteralText(decl.fallback), decl.fallback.type, T);
			}

			void EmitExternal(NodeId n) {
				const Node &node = m_g.body.nodes[n];
				const ExternalDecl &decl = m_g.externals[node.external];
				const BaseType T = decl.type.base;
				if (decl.read != ExternalRead::Value) {
					EmitListRead(n);
					return;
				}
				if (T == BaseType::Surface || !Emitted(T)) {
					return; // surfaces: Tree(); strings are static
				}
				const Binding *binding = node.external < m_gen.link.bindings.size() ? &m_gen.link.bindings[node.external] : nullptr;
				const BindingState state = binding ? binding->State(m_slice) : BindingState::Missing;
				std::array<string, 2> defaultGrads;
				const string fallback = ExternalDefault(n, T, defaultGrads);
				const string v = Var(n, 0);
				const bool dual = Dual(n) && IsFloatValued(T);
				Line(std::format("{} {} = {};", HlslType(T), v, fallback));
				m_val[n][0] = v;
				if (dual) {
					for (int axis = 0; axis < 2; ++axis) {
						const string gv = GradVar(n, 0, axis);
						Line(std::format("{} {} = {};", HlslType(T), gv, defaultGrads[axis].empty() ? Zero(T) : defaultGrads[axis]));
						m_grad[n][0][axis] = gv;
					}
				}
				if (state != BindingState::Bound && state != BindingState::Deferred) {
					if (binding && binding->marker) {
						// A marker declaration with no provider: every sample is marked (the provider defaults debug view).
						Line("MATERIALS_PROGRAM_NOTE_DEFAULT();");
						m_gen.out.notesDefaults = true;
					}
					return;
				}
				const ColorSpace space = state == BindingState::Bound ? binding->sourceColorSpace : decl.colorSpace;
				if (state == BindingState::Bound && binding->provider && binding->provider->slotClass != SlotClass::None && !binding->provider->timeDependent) {
					const ConstantClass cls = binding->provider->slotClass == SlotClass::PerInstance ? ConstantClass::PerInstance : ConstantClass::PerFrameDynamic;
					const ConstantLayout &layout = m_gen.program.layouts[static_cast<uint32_t>(cls)];
					const ConstantSlot *slot = nullptr;
					for (const ConstantSlot &sl : layout.slots) {
						if (sl.name == decl.name) {
							slot = &sl;
						}
					}
					if (!slot || IsMatrix(slot->type)) {
						m_gen.Report(Severity::Error, n, "no dynamic slot for " + decl.name);
						return;
					}
					// The slot's own byte offset: the host returns the row holding it, and false when that slot has no value.
					const string read = SlotRead(slot->type, slot->offset % 16, [](uint32_t) { return string("q"); });
					Line(std::format("{{ uint4 q; if (MaterialsHostLoadDynamicRow(s, {}u, {}u, q)) {{ {} = {}; }} }}", static_cast<uint32_t>(cls), slot->offset, v,
									 DecodeColor(Bcast(read, slot->type, T), T, space)));
					return;
				}
				const ProviderRegistration *provider = state == BindingState::Bound ? binding->provider.get() : nullptr;
				string condition;
				// A provider's read without a value at the sample takes the default and notes it (the provider defaults debug view);
				// a host value or an unbound stream does not.
				bool notes = false;
				if (provider && provider->shape == ProviderShape::Function) {
					// A Function provider (plan §3.3): its own HLSL, bool F(s, out float4 value, out float4 ddx, out float4 ddy), false
					// for no value at this sample (the default). It never reaches the host.
					if (provider->hlslFunction.empty()) {
						m_gen.Report(Severity::Error, n, "function provider " + provider->name + " has no HLSL function");
						return;
					}
					m_gen.Include(provider->hlslFile);
					condition = std::format("{}(s, q, qx, qy)", provider->hlslFunction);
					notes = true;
				} else if (provider && provider->shape == ProviderShape::ResourceView) {
					// A resource view (OP8.3): the generated accessor over the export, its fallback and its state
					// (materialProviderView.hlsli), addressed by the provider's standard addressing. It never reaches the host.
					condition = ViewRead(n, *provider);
					if (condition.empty()) {
						return;
					}
					notes = true;
				} else {
					// A host value, or a geometry stream (unbound, or bound to a stream provider): the host answers a stream per mesh
					// at the fetch, false where the sample's mesh has none (OP8.3; no presence bits in the instance row).
					const bool stream = state == BindingState::Deferred || (provider && provider->shape == ProviderShape::GeometryStream);
					const HlslInputSource source = stream ? HlslInputSource::Stream : HlslInputSource::Host;
					const uint32_t slot = m_gen.Input(decl.name, source, T, dual, false);
					condition = std::format("MaterialsHostInput(s, {}u, 0x{:08x}u, {}u, q, qx, qy)", static_cast<uint32_t>(source), HlslInputId(decl.name), slot);
					notes = provider != nullptr && provider->shape == ProviderShape::GeometryStream;
				}
				string assign = std::format("{} = {};", v, DecodeColor(FromFloat4("q", T), T, space));
				if (dual) {
					assign += std::format(" {} = {}; {} = {};", m_grad[n][0][0], FromFloat4("qx", T), m_grad[n][0][1], FromFloat4("qy", T));
				}
				if (notes || (binding && binding->marker)) {
					m_gen.out.notesDefaults = true;
					Line(std::format("{{ float4 q, qx, qy; if ({}) {{ {} }} else {{ MATERIALS_PROGRAM_NOTE_DEFAULT(); }} }}", condition, assign));
				} else {
					Line(std::format("{{ float4 q, qx, qy; if ({}) {{ {} }} }}", condition, assign));
				}
			}

			// A record list's read (OP9.2; plan §11.5 "Record lists"): br_list_count is the list's length at the sample, br_list_get one
			// field of record `index`, its default outside [0, count). A texture handle field is a MaterialsTexture from data
			// (MATERIALS_ROLE_DATA), the null texture where it has no record. Unbound (no provider, a rejected one): the count is 0 and
			// every field its default (the compiler folds both; a marker declaration notes them).
			void EmitListRead(NodeId n) {
				const Node &node = m_g.body.nodes[n];
				const ExternalDecl &decl = m_g.externals[node.external];
				const BaseType T = decl.type.base;
				const Binding *binding = node.external < m_gen.link.bindings.size() ? &m_gen.link.bindings[node.external] : nullptr;
				const BindingState state = binding ? binding->State(m_slice) : BindingState::Missing;
				const bool handle = IsTextureHandle(T);
				if (!handle && !Emitted(T)) {
					return;
				}
				const string v = Var(n, 0);
				if (handle) {
					Line(std::format("MaterialsTexture {} = MaterialsNullTexture();", v));
				} else if (decl.read == ExternalRead::ListCount) {
					Line(std::format("int {} = 0;", v));
				} else {
					std::array<string, 2> unused;
					Line(std::format("{} {} = {};", HlslType(T), v, ExternalDefault(n, T, unused)));
				}
				m_val[n][0] = v;
				const ProviderRegistration *provider = state == BindingState::Bound && binding ? binding->provider.get() : nullptr;
				if (!provider || !provider->IsRecordList()) {
					if (binding && binding->marker) {
						Line("MATERIALS_PROGRAM_NOTE_DEFAULT();");
						m_gen.out.notesDefaults = true;
					}
					return;
				}
				const string list = ListOpen(n, *provider);
				if (list.empty()) {
					return;
				}
				if (decl.read == ExternalRead::ListCount) {
					Line(std::format("{} = int({}.count);", v, list));
					return;
				}
				const RecordField *field = provider->FindField(decl.field);
				if (!field) {
					m_gen.Report(Severity::Error, n, "record list " + provider->name + " has no field " + decl.field);
					return;
				}
				const NodeDef &def = GetNodeDef(node.def);
				const uint32_t kIndex = def.InputIndex("index");
				const string index = kIndex != kInvalid ? Bcast(Raw(n, kIndex), InType(n, kIndex), BaseType::Integer) : string("0");
				const string i = m_gen.Unique("li");
				const string r = m_gen.Unique("lr");
				Line(std::format("const int {} = {};", i, index));
				Line(std::format("if ({} >= 0 && uint({}) < {}.count)", i, i, list));
				Line("{");
				Line(std::format("\tconst uint4 {} = MaterialsListRow({}, uint({}), {}u);", r, list, i, field->word / 4u));
				const uint32_t c = field->word % 4u;
				const char *lanes = "xyzw";
				const auto words = [&](uint32_t count) { return r + "." + std::string(lanes + c, count); };
				string value;
				switch (T) {
				case BaseType::Float: value = "asfloat(" + words(1) + ")"; break;
				case BaseType::Integer: value = "asint(" + words(1) + ")"; break;
				case BaseType::Boolean: value = "(" + words(1) + " != 0u)"; break;
				case BaseType::Vector2: value = "asfloat(" + words(2) + ")"; break;
				case BaseType::Vector3:
				case BaseType::Color3: value = "asfloat(" + words(3) + ")"; break;
				case BaseType::Vector4:
				case BaseType::Color4: value = "asfloat(" + words(4) + ")"; break;
				case BaseType::Filename:
				case BaseType::TextureArray:
				case BaseType::Texture3D:
				case BaseType::TextureCube: value = "MaterialsDataTexture(" + r + ")"; break; // every handle type: a span entry's words
				default:
					m_gen.Report(Severity::Error, n, std::string("a record field of type ") + TypeName(T));
					value = handle ? string("MaterialsNullTexture()") : Zero(T);
					break;
				}
				if (IsColorType(T)) {
					value = DecodeColor(value, T, binding->sourceColorSpace);
				}
				Line(std::format("\t{} = {};", v, value));
				Line("}");
			}

			// Opens a record list at the sample (materialProviderView.hlsli MaterialsListOpen): the coordinate its addressing names,
			// the cell's header, the provider's export and state named by their resources (each optional: absent, the list is empty).
			// Returns the MaterialsList variable, or empty after reporting an addressing with no generated accessor.
			string ListOpen(NodeId n, const ProviderRegistration &provider) {
				// Once per list and coordinate in a scope: the open is cached like an implicit input, so it is forgotten after
				// the lazy block or loop it was first made in.
				const string key = "list:" + provider.name;
				if (const auto it = m_implicit.find(key); it != m_implicit.end()) {
					return it->second;
				}
				const ViewAddressing addressing = ParseViewAddressing(provider.addressing);
				const char *input = addressing == ViewAddressing::WorldPlanar ? "Pworld" : addressing == ViewAddressing::Uv ? "uv0" : nullptr;
				if (!input) {
					m_gen.Report(Severity::Error, n,
								 std::format("record list {}: no accessor for addressing '{}' (world-planar and uv are generated)", provider.name, provider.addressing));
					return {};
				}
				m_gen.Include("MaterialsShaders/include/materialProviderView.hlsli");
				m_gen.NoteList(provider, addressing);
				const uint32_t slot = m_gen.Input(input, HlslInputSource::Host, addressing == ViewAddressing::Uv ? BaseType::Vector2 : BaseType::Vector3, false, true);
				const string list = m_gen.Unique("l");
				Line(std::format("MaterialsList {} = MaterialsListEmpty();", list));
				Line(std::format("{{ float4 c, cx, cy; if (MaterialsHostInput(s, MATERIALS_INPUT_HOST, 0x{:08x}u, {}u, c, cx, cy)) {{ {} = MaterialsListOpen({}u, c, "
								 "OptionalResourceDescriptorIndex({}), OptionalResourceDescriptorIndex({}), {}u); }} }}",
								 HlslInputId(input), slot, list, static_cast<uint32_t>(addressing), provider.exportName, provider.stateResource, provider.recordStride));
				m_implicit[key] = list;
				return list;
			}

			// The texture handle behind an image's or a custom node's handle input when it is a value from data (a record list's
			// field, OP9.2), or nullopt for a binding role.
			std::optional<string> DataHandle(NodeId n, uint32_t k) {
				const Input &in = In(n, k);
				if (in.source != InputSource::Connection) {
					return std::nullopt;
				}
				const Node &src = m_g.body.nodes[in.port.node];
				if (src.cls != NodeClass::External || src.external >= m_g.externals.size() || m_g.externals[src.external].read != ExternalRead::ListField) {
					return std::nullopt;
				}
				return Port(in.port);
			}

			// A resource view's read (OP8.3; plan §3.3 "Resource view"): the coordinate its standard addressing names, read from the
			// host (the world position, or UV set 0), then MaterialsViewRead over the provider's export, fallback and state, named by
			// their resources (the slot scan binds them; each is optional: a pass whose graph lacks one reads it as absent). Returns
			// the condition (q, qx, qy set when true), or empty after reporting an addressing with no generated accessor.
			string ViewRead(NodeId n, const ProviderRegistration &provider) {
				const ViewAddressing addressing = ParseViewAddressing(provider.addressing);
				const char *input = addressing == ViewAddressing::WorldPlanar ? "Pworld" : addressing == ViewAddressing::Uv ? "uv0" : nullptr;
				if (!input || provider.exportName.empty() || provider.fallbackResource.empty() || provider.stateResource.empty()) {
					m_gen.Report(Severity::Error, n,
								 std::format("resource view {}: no accessor for addressing '{}' with export '{}', fallback '{}', state '{}' (world-planar and uv "
											 "are generated)",
											 provider.name, provider.addressing, provider.exportName, provider.fallbackResource, provider.stateResource));
					return {};
				}
				m_gen.Include("MaterialsShaders/include/materialProviderView.hlsli");
				const uint32_t slot = m_gen.Input(input, HlslInputSource::Host, addressing == ViewAddressing::Uv ? BaseType::Vector2 : BaseType::Vector3, false, true);
				const string coord = m_gen.Unique("vc");
				const string present = m_gen.Unique("vp");
				Line(std::format("float4 {}, {}x, {}y;", coord, coord, coord));
				Line(std::format("const bool {} = MaterialsHostInput(s, MATERIALS_INPUT_HOST, 0x{:08x}u, {}u, {}, {}x, {}y);", present, HlslInputId(input), slot, coord,
								 coord, coord));
				return std::format("{} && MaterialsViewRead({}u, {}, {}x, {}y, OptionalResourceDescriptorIndex({}), OptionalResourceDescriptorIndex({}), "
								   "OptionalResourceDescriptorIndex({}), q, qx, qy)",
								   present, static_cast<uint32_t>(addressing), coord, coord, coord, provider.exportName, provider.fallbackResource,
								   provider.stateResource);
			}

			// A custom node's HLSL function (its own, else its registered function provider's), its file included; empty when it
			// has none (reported).
			string CustomFunction(NodeId n) {
				const Node &node = m_g.body.nodes[n];
				const CustomNodeDef &def = m_g.customDefs[node.def];
				string file = def.hlslFile, function = def.hlslFunction;
				if (file.empty() && node.def < m_gen.link.customProviders.size() && m_gen.link.customProviders[node.def]) {
					file = m_gen.link.customProviders[node.def]->hlslFile;
					function = m_gen.link.customProviders[node.def]->hlslFunction;
				}
				if (function.empty()) {
					m_gen.Report(Severity::Error, n, "custom node " + def.name + " has no HLSL implementation");
					return {};
				}
				m_gen.Include(file);
				return function;
			}

			// A custom node's input arguments after the sample: values (offset along `axis` for three-point evaluation), texture
			// handles by role, a passthrough input as a dual, and every float input as a dual when `provided`.
			std::vector<string> CustomInputArgs(NodeId n, int axis, bool provided) {
				const CustomNodeDef &def = m_g.customDefs[m_g.body.nodes[n].def];
				std::vector<string> args{"s"};
				for (uint32_t k = 0; k < def.inputs.size(); ++k) {
					const BaseType t = def.inputs[k].type.base;
					if (IsTextureHandle(t)) {
						if (const std::optional<string> h = DataHandle(n, k)) {
							args.push_back(*h); // a handle from data (OP9.2): the function samples it as any MaterialsTexture
							continue;
						}
						const uint32_t literal = FileLiteral(n, k);
						const auto role = m_gen.roleOfLiteral.find(literal);
						if (role == m_gen.roleOfLiteral.end()) {
							m_gen.Report(Severity::Error, n, "a texture handle input without a binding role");
							args.push_back("MaterialsRoleTexture(row, 0xffffffffu)");
						} else {
							args.push_back(std::format("MaterialsRoleTexture(row, {}u)", role->second));
						}
						continue;
					}
					if (!Emitted(t)) {
						continue;
					}
					string v = Bcast(Raw(n, k), InType(n, k), t);
					const string d = axis >= 0 ? RawGrad(n, k, axis) : string();
					if (!d.empty()) {
						v = "(" + v + " + " + Bcast(d, InType(n, k), t) + ")";
					}
					args.push_back(v);
					// A passthrough node receives its derivative input as a dual (language reference §3.8): the value, then its
					// screen gradients (zero where the input carries none), whether or not this node is dual.
					if (def.derivative == DerivativeRule::Passthrough && def.inputs[k].name == def.derivativeInput && IsFloatValued(t)) {
						for (int a = 0; a < 2; ++a) {
							const string g = RawGrad(n, k, a);
							args.push_back(g.empty() ? Zero(t) : Bcast(g, InType(n, k), t));
						}
					}
					if (provided && IsFloatValued(t)) {
						for (int a = 0; a < 2; ++a) {
							const string g = RawGrad(n, k, a);
							args.push_back(g.empty() ? Zero(t) : Bcast(g, InType(n, k), t));
						}
					}
				}
				return args;
			}

			// A custom surface node's call (OP7.2): bool Fn(s, <inputs as EmitCustom passes them>, out MaterialsClosure c), with its
			// inputs as duals under the provided rule (whatever the node's own dual: its output is a surface). The closure is held
			// to the declared shape: a Slab, its glint cleared unless the shape has one. Returns the presence variable, or "false"
			// when the node has no implementation.
			string EmitCustomSurface(NodeId n, const string &var) {
				const CustomNodeDef &def = m_g.customDefs[m_g.body.nodes[n].def];
				Line(std::format("MaterialsClosure {} = MaterialsDefaultClosure();", var));
				const string function = CustomFunction(n);
				if (function.empty()) {
					return "false";
				}
				std::vector<string> args = CustomInputArgs(n, -1, def.derivative == DerivativeRule::Provided);
				args.push_back(var);
				string text = function + "(";
				for (size_t i = 0; i < args.size(); ++i) {
					text += (i ? ", " : "") + args[i];
				}
				const string present = "cp" + std::to_string(n);
				Line(std::format("const bool {} = {});", present, text));
				Line(std::format("{}.kind = 0u;", var));
				if (def.surface.Glints() == 0) {
					Line(std::format("{}.flags &= ~(MATERIALS_CLOSURE_GLINT | MATERIALS_CLOSURE_GLINT_COORD);", var));
				}
				return present;
			}

			void EmitCustom(NodeId n) {
				const Node &node = m_g.body.nodes[n];
				const CustomNodeDef &def = m_g.customDefs[node.def];
				const string function = CustomFunction(n);
				if (function.empty()) {
					return;
				}
				const GradientRule rule = Rule(n);
				const bool dual = Dual(n);
				const auto call = [&](int axis, const string &suffix, bool provided) {
					std::vector<string> args = CustomInputArgs(n, axis, provided);
					std::vector<string> outs;
					for (uint32_t o = 0; o < def.outputs.size(); ++o) {
						const BaseType t = def.outputs[o].type.base;
						const string tmp = std::format("o{}{}_{}", n, suffix, o);
						Line(std::format("{} {};", HlslType(t), tmp));
						args.push_back(tmp);
						outs.push_back(tmp);
						if (provided && IsFloatValued(t)) {
							for (int a = 0; a < 2; ++a) {
								const string g = tmp + (a == 0 ? "dx" : "dy");
								Line(std::format("{} {};", HlslType(t), g));
								args.push_back(g);
							}
						}
					}
					string text = function + "(";
					for (size_t i = 0; i < args.size(); ++i) {
						text += (i ? ", " : "") + args[i];
					}
					Line(text + ");");
					return outs;
				};
				const bool provided = dual && rule == GradientRule::Provided;
				const std::vector<string> outs = call(-1, "", provided);
				for (uint32_t o = 0; o < outs.size(); ++o) {
					m_val[n][o] = outs[o];
				}
				if (!dual) {
					return;
				}
				for (uint32_t o = 0; o < def.outputs.size(); ++o) {
					const BaseType t = def.outputs[o].type.base;
					if (!IsFloatValued(t)) {
						continue;
					}
					if (rule == GradientRule::Provided) {
						m_grad[n][o] = {outs[o] + "dx", outs[o] + "dy"};
					} else if (rule == GradientRule::Passthrough) {
						uint32_t k = kInvalid;
						for (uint32_t i = 0; i < def.inputs.size(); ++i) {
							if (def.inputs[i].name == def.derivativeInput) {
								k = i;
							}
						}
						if (k != kInvalid && FloatComponents(def.inputs[k].type.base) == FloatComponents(t)) {
							for (int axis = 0; axis < 2; ++axis) {
								const string d = RawGrad(n, k, axis);
								m_grad[n][o][axis] = d.empty() ? string() : Bcast(d, InType(n, k), t);
							}
						}
					}
				}
				if (rule == GradientRule::Finite) {
					for (int axis = 0; axis < 2; ++axis) {
						const std::vector<string> shifted = call(axis, axis == 0 ? "px" : "py", false);
						for (uint32_t o = 0; o < def.outputs.size(); ++o) {
							const BaseType t = def.outputs[o].type.base;
							if (IsFloatValued(t)) {
								DefineGrad(n, o, axis, std::format("({}){} - {}", HlslType(t), shifted[o], outs[o]));
							}
						}
					}
				}
			}

			// --- Closures (MaterialReference.cpp MakeClosure) ---

			string EmitClosure(NodeId n) {
				const Node &node = m_g.body.nodes[n];
				const KindSchema &schema = GetKindSchema(node.def);
				const string c = "cl" + std::to_string(n);
				DeclareClosure(c, "MaterialsDefaultClosure()");
				Line(std::format("{}.kind = {}u;", c, static_cast<uint32_t>(schema.kind)));
				string medium = "false", glint = "false", glintCoord = "0u";
				struct RecordPart {
					uint32_t index = 0;
					uint32_t order = 0;
					string value;
					uint32_t count = 0;
				};
				std::vector<RecordPart> record;
				for (uint32_t k = 0; k < schema.inputs.size(); ++k) {
					const KindSchemaInput &si = schema.inputs[k];
					const BaseType t = si.type.base;
					string v = Bcast(Raw(n, k), InType(n, k), t);
					if (IsFloatValued(t)) {
						Value def = si.defaultValue;
						def.type = t;
						v = std::format("MaterialsFinite({}, {})", v, LiteralText(def));
					}
					switch (si.role) {
					case KindInputRole::DiffuseAlbedo:
					case KindInputRole::F0:
					case KindInputRole::F90:
					case KindInputRole::Roughness:
					case KindInputRole::DiffuseRoughness:
					case KindInputRole::MediumTransmittance: v = "saturate(" + v + ")"; break;
					case KindInputRole::Emission: v = std::format("max({}, 0.0f)", v); break;
					case KindInputRole::MediumDistance: v = std::format("max({}, 1.0e-9f)", v); break;
					default: break;
					}
					switch (si.role) {
					case KindInputRole::DiffuseAlbedo: Line(std::format("{}.diffuseAlbedo = {};", c, Bcast(v, t, BaseType::Vector3))); break;
					case KindInputRole::F0: Line(std::format("{}.f0 = {};", c, Bcast(v, t, BaseType::Vector3))); break;
					case KindInputRole::F90:
						// An F90 of exactly 1 (the default) is saturate(50 F0) (MaterialReference.cpp MakeClosure). F0 comes first.
						Line(std::format("{}.f90 = {};", c, Bcast(v, t, BaseType::Vector3)));
						Line(std::format("if (all({0}.f90 == 1.0f)) {0}.f90 = saturate({0}.f0 * 50.0f);", c));
						break;
					case KindInputRole::Roughness: Line(std::format("{}.roughness = {};", c, Bcast(v, t, BaseType::Float))); break;
					case KindInputRole::DiffuseRoughness: Line(std::format("{}.diffuseRoughness = {};", c, Bcast(v, t, BaseType::Float))); break;
					case KindInputRole::Emission: Line(std::format("{}.emission = {};", c, Bcast(v, t, BaseType::Vector3))); break;
					case KindInputRole::Medium: medium = Bcast(v, t, BaseType::Boolean); break;
					case KindInputRole::MediumTransmittance: Line(std::format("{}.mediumTransmittance = {};", c, Bcast(v, t, BaseType::Vector3))); break;
					case KindInputRole::MediumDistance: Line(std::format("{}.mediumDistance = {};", c, Bcast(v, t, BaseType::Float))); break;
					case KindInputRole::Glint: glint = Bcast(v, t, BaseType::Boolean); break;
					case KindInputRole::GlintDensity: Line(std::format("{}.glint.x = {};", c, Bcast(v, t, BaseType::Float))); break;
					case KindInputRole::GlintMicroRoughness: Line(std::format("{}.glint.y = {};", c, Bcast(v, t, BaseType::Float))); break;
					case KindInputRole::GlintFilterWidth: Line(std::format("{}.glint.z = {};", c, Bcast(v, t, BaseType::Float))); break;
					case KindInputRole::GlintTexcoord: {
						// Connected: the lattice's coordinate and its screen derivatives (a gradient consumer); else the host's UV set 0.
						const std::span<const Input> ins = m_g.InputsOf(m_g.body, n);
						if (k >= ins.size() || ins[k].source != InputSource::Connection) {
							break;
						}
						const BaseType from = InType(n, k);
						const string dx = RawGrad(n, k, 0), dy = RawGrad(n, k, 1);
						Line(std::format("{}.glintUv = {};", c, Bcast(v, t, BaseType::Vector2)));
						Line(std::format("{}.glintGrad = float4({}, {});", c, dx.empty() ? "0.0f.xx" : Bcast(dx, from, BaseType::Vector2),
										 dy.empty() ? "0.0f.xx" : Bcast(dy, from, BaseType::Vector2)));
						glintCoord = "MATERIALS_CLOSURE_GLINT_COORD";
						break;
					}
					case KindInputRole::Normal: {
						const string nn = "nn" + std::to_string(n);
						Line(std::format("const float3 {} = {};", nn, Bcast(v, t, BaseType::Vector3)));
						const string fallback = Implicit("Nworld", "float3(0.0f, 0.0f, 1.0f)");
						Line(std::format("{}.normal = MaterialsClosureNormal({}, {});", c, nn, fallback));
						break;
					}
					case KindInputRole::Record: record.push_back({si.recordIndex, k, v, std::max(FloatComponents(t), 1u)}); break;
					}
				}
				std::stable_sort(record.begin(), record.end(), [](const RecordPart &a, const RecordPart &b) { return a.index < b.index; });
				uint32_t at = 0;
				for (const RecordPart &part : record) {
					const BaseType t = schema.inputs[part.order].type.base;
					for (uint32_t comp = 0; comp < part.count; ++comp) {
						if (at >= 8) {
							m_gen.Report(Severity::Error, n, "a kind's record inputs exceed eight components");
							break;
						}
						// Floats 4-7 go to record1 (a kind with an 8-word record; SLAB_REGISTERED_RECORD_WORDS is 8 when one is registered).
						const string value = FloatComponents(t) > 1 ? "(" + part.value + ")." + kSwizzle[comp] : Bcast(part.value, t, BaseType::Float);
						Line(std::format("{}.{}.{} = {};", c, at < 4 ? "record" : "record1", kSwizzle[at % 4], value));
						++at;
					}
				}
				const bool slab = schema.kind == ClosureKind::Slab;
				Line(std::format("{}.flags = (({} && {}) ? MATERIALS_CLOSURE_MEDIUM : 0u) | ({} ? MATERIALS_CLOSURE_GLINT : 0u) | {};", c, slab ? "true" : "false",
								 medium, glint, glintCoord));
				Line(std::format("if (({}.flags & MATERIALS_CLOSURE_MEDIUM) == 0u) {{ {}.mediumTransmittance = 1.0f.xxx; {}.mediumDistance = 1.0f; }}", c, c, c));
				return c;
			}

			// --- Folds (OP9.3; MaterialGraph.h "Folds", Materials_Codegen.md "Folds") ---

			// The nodes between fold index `index` and combining node `fold` that read the index: the loop's body (the reference's
			// FoldRegion). An earlier combining node of the same index closes its own loop.
			std::vector<NodeId> FoldRegion(NodeId index, NodeId fold) const {
				std::vector<NodeId> region;
				if (index >= fold) {
					return region;
				}
				std::vector<bool> reads(fold, false);
				reads[index] = true;
				for (NodeId x = index + 1; x < fold; ++x) {
					const Node &node = m_g.body.nodes[x];
					const std::span<const Input> ins = m_g.InputsOf(m_g.body, x);
					bool r = false;
					for (const Input &in : ins) {
						r = r || (in.source == InputSource::Connection && in.port.node < x && reads[in.port.node]);
					}
					if (r && node.cls == NodeClass::Value && IsBrFoldCombineOp(GetNodeDef(node.def).op) && !ins.empty() &&
						ins[0].source == InputSource::Connection && ins[0].port.node == index) {
						r = false;
					}
					reads[x] = r;
					if (r) {
						region.push_back(x);
					}
				}
				return region;
			}

			// A closure leaf's variable ready to merge: a pending merge (a parameter mix in the body) is done in place; another shape
			// is reported (validation admits one closure only).
			string FoldLeaf(NodeId n, int t) {
				if (t < 0) {
					return {};
				}
				const STree &x = trees[t];
				if (x.k == STree::K::Merged && x.pending) {
					Line(std::format("MaterialsFitPendingMerge({}, {}, {});", x.var, x.source, x.m));
					return x.var;
				}
				if (x.k == STree::K::Closure || x.k == STree::K::Field || x.k == STree::K::Merged) {
					return x.var;
				}
				m_gen.Report(Severity::Error, n, "a parameter fold over a surface that is not one closure");
				return {};
			}

			// A fold's loop: n = clamp(count, 0, max) elements, the body's nodes emitted inside the loop with the index reading the
			// loop counter, their inputs from outside emitted before it (and the record lists they read opened before it).
			void EmitFold(NodeId n) {
				const Node &node = m_g.body.nodes[n];
				const NodeDef &def = GetNodeDef(node.def);
				const uint32_t kIndex = def.InputIndex("index"), kValue = def.InputIndex("value"), kDefault = def.InputIndex("default");
				const uint32_t kAux = def.op == Op::BrFoldArgmax ? def.InputIndex("key") : def.InputIndex("weight");
				const Input &indexIn = In(n, kIndex);
				if (indexIn.source != InputSource::Connection || GetNodeDef(m_g.body.nodes[indexIn.port.node].def).op != Op::BrFoldIndex) {
					m_gen.Report(Severity::Error, n, "a fold whose index is not a br_fold_index");
					return;
				}
				const NodeId index = indexIn.port.node;
				const NodeDef &indexDef = GetNodeDef(m_g.body.nodes[index].def);
				const Input &maxIn = In(index, indexDef.InputIndex("max"));
				const int32_t max = maxIn.source == InputSource::Literal ? std::clamp(m_g.literals[maxIn.literal].i, 0, kFoldMaxLimit) : 0;
				const std::vector<NodeId> region = FoldRegion(index, n);
				std::vector<bool> inRegion(n + 1, false);
				for (NodeId r : region) {
					inRegion[r] = true;
				}
				inRegion[index] = true;

				// Before the loop: the count, the default, and what the body reads from outside it.
				const string count = Bcast(Raw(index, indexDef.InputIndex("count")), InType(index, indexDef.InputIndex("count")), BaseType::Integer);
				const string fN = "fn" + std::to_string(n), fi = "fi" + std::to_string(n);
				Line(std::format("const uint {} = uint(clamp({}, 0, {}));", fN, count, max));
				const BaseType T = OutType(n, 0);
				const bool surface = def.op == Op::BrFoldMix;
				string defaultValue;
				int defaultTree = -1;
				if (surface) {
					defaultTree = m_weightsOnly ? (In(n, kDefault).source == InputSource::Literal ? -1 : 0) : Tree(In(n, kDefault));
				} else {
					defaultValue = Raw(n, kDefault);
				}
				for (NodeId r : region) {
					for (const Input &in : m_g.InputsOf(m_g.body, r)) {
						if (in.source == InputSource::Connection && !inRegion[in.port.node]) {
							const Node &src = m_g.body.nodes[in.port.node];
							if (src.cls == NodeClass::Value || src.cls == NodeClass::External || src.cls == NodeClass::Custom) {
								Emit(in.port.node);
							}
						}
					}
					const Node &rn = m_g.body.nodes[r];
					if (rn.cls == NodeClass::External && rn.external < m_g.externals.size() && m_g.externals[rn.external].read == ExternalRead::ListField) {
						const Binding *b = rn.external < m_gen.link.bindings.size() ? &m_gen.link.bindings[rn.external] : nullptr;
						if (b && b->State(m_slice) == BindingState::Bound && b->provider && b->provider->IsRecordList()) {
							ListOpen(r, *b->provider);
						}
					}
				}

				// Accumulators.
				const string v0 = Var(n, 0), v1 = node.outputCount > 1 ? Var(n, 1) : string();
				const bool dual = Dual(n) && IsFloatValued(T);
				string has, acc, so;
				bool emptyDefault = false;
				switch (def.op) {
				case Op::BrFoldSum:
					Line(std::format("{} {} = {};", HlslType(T), v0, Bcast(defaultValue, InType(n, kDefault), T)));
					if (dual) {
						for (int axis = 0; axis < 2; ++axis) {
							const string d = RawGrad(n, kDefault, axis);
							Line(std::format("{} {} = {};", HlslType(T), GradVar(n, 0, axis), d.empty() ? Zero(T) : Bcast(d, InType(n, kDefault), T)));
						}
					}
					break;
				case Op::BrFoldArgmax:
					Line(std::format("{} {} = {};", HlslType(T), v0, Bcast(defaultValue, InType(n, kDefault), T)));
					Line(std::format("float {} = 0.0f;", v1));
					has = "fh" + std::to_string(n);
					Line(std::format("bool {} = false;", has));
					if (dual) {
						for (int axis = 0; axis < 2; ++axis) {
							const string d = RawGrad(n, kDefault, axis);
							Line(std::format("{} {} = {};", HlslType(T), GradVar(n, 0, axis), d.empty() ? Zero(T) : Bcast(d, InType(n, kDefault), T)));
						}
					}
					break;
				default: {
					// A parameter fold: W, and (surface slice) the accumulated closure, the weights so far and whether an element came.
					Line(std::format("float {} = 0.0f;", v1));
					emptyDefault = defaultTree < 0;
					if (!m_weightsOnly) {
						m_gen.Include("MaterialsShaders/include/materialFold.hlsli");
						acc = "fa" + std::to_string(n);
						so = "fs" + std::to_string(n);
						has = "fh" + std::to_string(n);
						Line(std::format("MaterialsClosure {} = MaterialsDefaultClosure();", acc));
						Line(std::format("float {} = 0.0f;", so));
						Line(std::format("bool {} = false;", has));
					}
					break;
				}
				}

				// The loop. The body's nodes are emitted inside it and forgotten after it (a second loop over the same index emits them
				// again); so is anything else first emitted inside it.
				const std::vector<bool> done = m_done;
				const std::vector<int> treeState = m_tree;
				const std::map<string, string> implicit = m_implicit;
				const NodeId block = m_block;
				const int blockSide = m_side;
				Line(std::format("[loop] for (uint {0} = 0u; {0} < {1}; ++{0})", fi, fN));
				Line("{");
				m_indent += "\t";
				m_block = n;
				m_side = 2;
				m_done[index] = true;
				m_val[index].assign(1, std::format("int({})", fi));
				m_grad[index].assign(1, {string(), string()});
				switch (def.op) {
				case Op::BrFoldSum: {
					const string value = Bcast(Raw(n, kValue), InType(n, kValue), T);
					Line(std::format("{} += {};", v0, value));
					if (dual) {
						for (int axis = 0; axis < 2; ++axis) {
							const string d = RawGrad(n, kValue, axis);
							if (!d.empty()) {
								Line(std::format("{} += {};", GradVar(n, 0, axis), Bcast(d, InType(n, kValue), T)));
							}
						}
					}
					break;
				}
				case Op::BrFoldArgmax: {
					const string value = Bcast(Raw(n, kValue), InType(n, kValue), T);
					const string key = Bcast(Raw(n, kAux), InType(n, kAux), BaseType::Float);
					const string kv = "fk" + std::to_string(n);
					Line(std::format("const float {} = {};", kv, key));
					Line(std::format("if (!{0} || {1} > {2})", has, kv, v1));
					Line("{");
					Line(std::format("\t{} = {};", v0, value));
					Line(std::format("\t{} = {};", v1, kv));
					Line(std::format("\t{} = true;", has));
					if (dual) {
						for (int axis = 0; axis < 2; ++axis) {
							const string d = RawGrad(n, kValue, axis);
							Line(std::format("\t{} = {};", GradVar(n, 0, axis), d.empty() ? Zero(T) : Bcast(d, InType(n, kValue), T)));
						}
					}
					Line("}");
					break;
				}
				default: {
					const string w = "fw" + std::to_string(n);
					Line(std::format("const float {} = max(MaterialsFinite({}, 0.0f), 0.0f);", w, Bcast(Raw(n, kAux), InType(n, kAux), BaseType::Float)));
					Line(std::format("{} += {};", v1, w));
					if (!m_weightsOnly) {
						// The chain of pairwise merges: element i at w_i over the weights so far (c_i / C_i; the scale cancels).
						const int t = Tree(In(n, kValue));
						const string e = FoldLeaf(n, t);
						if (!e.empty()) {
							Line(std::format("{} += {};", so, w));
							Line(std::format("if (!{0}) {{ {1} = {2}; {0} = true; }}", has, acc, e));
							Line(std::format("else {{ MaterialsFoldMerge({}, {}, {} > 0.0f ? saturate({} / {}) : 0.0f); }}", acc, e, so, w, so));
							if (m_foldTree.find(n) == m_foldTree.end()) {
								STree leaf = trees[t];
								leaf.k = STree::K::Closure;
								leaf.pending = false;
								leaf.var = acc;
								leaf.label = "c" + std::to_string(n); // the merge is the fold's closure (MaterialReference.cpp MergeFold)
								m_foldTree[n] = Push(leaf);
							}
						}
					}
					break;
				}
				}
				m_indent.pop_back();
				Line("}");
				m_block = block;
				m_side = blockSide;
				m_implicit = implicit;
				for (NodeId x = 0; x < m_done.size(); ++x) {
					if (m_done[x] && !done[x]) {
						m_done[x] = false;
						m_val[x].clear();
						m_grad[x].clear();
					}
				}
				for (NodeId x = 0; x < m_tree.size(); ++x) {
					if (x != n) {
						m_tree[x] = treeState[x];
					}
				}
				m_done[n] = true; // this node (Emit set it before the loop)

				if (def.op == Op::BrFoldSum || def.op == Op::BrFoldArgmax) {
					m_val[n][0] = v0;
					if (def.op == Op::BrFoldArgmax) {
						m_val[n][1] = v1;
					}
					if (dual) {
						m_grad[n][0] = {GradVar(n, 0, 0), GradVar(n, 0, 1)};
					}
					return;
				}
				m_val[n][1] = v1;
				if (m_weightsOnly) {
					STree leaf;
					leaf.k = STree::K::Closure;
					leaf.node = n;
					leaf.label = "c" + std::to_string(n);
					m_foldTree[n] = Push(leaf);
				}
				const auto it = m_foldTree.find(n);
				if (it == m_foldTree.end()) {
					return;
				}
				if (emptyDefault) {
					const string w = FloatVar("sw", std::format("MaterialsWeight01(min({}, 1.0f))", v1));
					m_foldTree[n] = Weight(it->second, w, m_gen.Unique("u"), false);
					return;
				}
				if (!m_weightsOnly) {
					// The default last, at fill = max(0, 1 - W) / max(1, W) (the elements' coefficients and fill sum to 1); with no
					// element, the default.
					const string d = FoldLeaf(n, defaultTree);
					if (!d.empty()) {
						Line(std::format("if (!{}) {{ {} = {}; }}", has, acc, d));
						Line(std::format("else {{ MaterialsFoldMerge({}, {}, max(1.0f - {}, 0.0f) / max({}, 1.0f)); }}", acc, d, v1, v1));
					}
				}
			}

			// --- The surface tree (MaterialReference.cpp Lower, Blend; SlabNormalForm.cpp Emit) ---

			std::vector<STree> trees;

			int Push(STree t) {
				trees.push_back(std::move(t));
				return static_cast<int>(trees.size() - 1);
			}

			// The identity of a weight input: the port it reads (through dot nodes); a literal is its own value.
			string Identity(NodeId n, uint32_t k) {
				const Input &in = In(n, k);
				if (in.source == InputSource::Literal) {
					return m_gen.Unique("u");
				}
				slab::mg::Port p = in.port;
				for (;;) {
					const Node &src = m_g.body.nodes[p.node];
					if (src.cls == NodeClass::Value && src.inputCount > 0 && GetNodeDef(src.def).op == Op::Dot) {
						const Input &up = m_g.InputsOf(m_g.body, p.node)[0];
						if (up.source == InputSource::Connection) {
							p = up.port;
							continue;
						}
						return m_gen.Unique("u");
					}
					break;
				}
				return std::format("p{}_{}", p.node, p.output);
			}

			int Weight(int a, const string &w, const string &wid, bool inverted) {
				if (a < 0) {
					return -1;
				}
				STree t;
				t.k = STree::K::Weight;
				t.a = a;
				t.w = w;
				t.wid = wid;
				t.inverted = inverted;
				return Push(t);
			}

			int MixOf(int bg, int fg, const string &w, const string &wid) {
				if (bg < 0 && fg < 0) {
					return -1;
				}
				if (bg < 0) {
					return Weight(fg, w, wid, false);
				}
				if (fg < 0) {
					return Weight(bg, w, wid, true); // Mix(bg, empty, m): bg at 1 - m (the stand-in is pruned)
				}
				STree t;
				t.k = STree::K::Mix;
				t.a = bg;
				t.b = fg;
				t.w = w;
				t.wid = wid;
				return Push(t);
			}

			string FloatVar(const char *prefix, const string &expr) {
				const string v = m_gen.Unique(prefix);
				if (m_gateDecls) {
					// Inside a gate's block (Gated): declared before the outermost gate's branch, which the form reads after it; 0 while
					// the gate is closed (the weights beneath it are 0 then).
					m_gateDecls->push_back(std::format("float {} = 0.0f;", v));
					Line(std::format("{} = {};", v, expr));
				} else {
					Line(std::format("const float {} = {};", v, expr));
				}
				return v;
			}

			// --- Runtime gates (D193 (b); MaterialHlsl.h HlslGate) ---

			// A closure variable: declared in place, or inside a gate's block declared before the outermost gate's branch (the form
			// reads it after the block) and assigned in place.
			void DeclareClosure(const string &var, const string &init) {
				if (m_gateDecls) {
					m_gateDecls->push_back(std::format("MaterialsClosure {} = MaterialsDefaultClosure();", var));
					Line(std::format("{} = {};", var, init));
				} else {
					Line(std::format("MaterialsClosure {} = {};", var, init));
				}
			}

			// The float material-constant slots any one of which at zero makes input k of node n zero: through multiplies and dot and
			// constant nodes. Empty when none is known.
			void ZeroSlots(NodeId n, uint32_t k, std::set<uint32_t> &out, int depth = 0) const {
				if (depth > 32 || k == kInvalid) {
					return;
				}
				const Input &in = In(n, k);
				if (in.source == InputSource::Literal) {
					const auto slot = m_gen.slotOfLiteral.find(in.literal);
					if (slot != m_gen.slotOfLiteral.end() && m_gen.program.Constants().slots[slot->second].type == BaseType::Float) {
						out.insert(slot->second);
					}
					return;
				}
				const NodeId x = in.port.node;
				const Node &src = m_g.body.nodes[x];
				if (src.cls != NodeClass::Value || src.inputCount == 0 || src.outputCount != 1) {
					return;
				}
				const NodeDef &def = GetNodeDef(src.def);
				if (def.op == Op::Multiply) {
					for (const char *name : {"in1", "in2"}) {
						ZeroSlots(x, def.InputIndex(name), out, depth + 1);
					}
				} else if (def.op == Op::Dot || def.op == Op::Constant) {
					ZeroSlots(x, 0, out, depth + 1);
				}
			}

			// Whether node n sits beneath a Parameter-mode Mix (whose merge reads both sides' parameters, so neither may be skipped).
			bool UnderBlend(NodeId n) {
				if (m_underBlend.empty()) {
					m_underBlend.assign(m_g.body.nodes.size() + 1, false);
					for (NodeId x = 0; x < m_g.body.nodes.size(); ++x) {
						const Node &node = m_g.body.nodes[x];
						if (node.cls != NodeClass::Mix) {
							continue;
						}
						const std::optional<string> mode = StaticString(x, GetNodeDef(node.def).InputIndex("mode"));
						if (!mode || *mode != "parameter") {
							continue;
						}
						const std::vector<bool> cone = Cone(x, kInvalid);
						for (NodeId y = 0; y < cone.size(); ++y) {
							m_underBlend[y] = m_underBlend[y] || cone[y];
						}
					}
				}
				return n < m_underBlend.size() && m_underBlend[n];
			}

			// Whether what input k of n reads can be emitted inside a gate's block: the surface slice, no Parameter-mode Mix above n,
			// and below it only closures, extensions, layers, weights and mixes no one else reads (field and custom surfaces and folds
			// keep their place). Value nodes others read are emitted before the branch (GateShared).
			bool Gateable(NodeId n, uint32_t k) {
				if (!RuntimeGates() || m_weightsOnly || m_slice != Slice::Surface || k == kInvalid || UnderBlend(n)) {
					return false;
				}
				const std::vector<bool> only = m_gen.Exclusive(n, k);
				const std::vector<bool> cone = Cone(n, k);
				for (NodeId x = 0; x < cone.size(); ++x) {
					if (!cone[x]) {
						continue;
					}
					const Node &node = m_g.body.nodes[x];
					switch (node.cls) {
					case NodeClass::Closure:
					case NodeClass::Extension:
					case NodeClass::Layer:
					case NodeClass::Weight:
						if (!only[x] || m_tree[x] != -2) {
							return false;
						}
						break;
					case NodeClass::Mix: {
						const std::optional<string> mode = StaticString(x, GetNodeDef(node.def).InputIndex("mode"));
						if (!only[x] || m_tree[x] != -2 || (mode && *mode == "parameter")) {
							return false;
						}
						break;
					}
					case NodeClass::External:
						if (m_g.externals[node.external].type.base == BaseType::Surface) {
							return false;
						}
						break;
					case NodeClass::Custom:
						if (m_g.customDefs[node.def].IsSurface()) {
							return false;
						}
						break;
					case NodeClass::Value:
						if (IsBrFoldCombineOp(GetNodeDef(node.def).op) || GetNodeDef(node.def).op == Op::BrFoldMix) {
							return false;
						}
						break;
					default: break;
					}
				}
				return true;
			}

			// The value nodes input k of n reads that others read too: emitted before the gate's branch.
			void GateShared(NodeId n, uint32_t k) {
				const std::vector<bool> only = m_gen.Exclusive(n, k);
				const std::vector<bool> cone = Cone(n, k);
				for (NodeId x = 0; x < cone.size(); ++x) {
					if (cone[x] && !only[x] && m_g.body.nodes[x].cls != NodeClass::Closure) {
						Emit(x);
					}
				}
			}

			// The gate's condition over its slots, and its entry in the program's gates (one per distinct slot set).
			string GateCondition(const std::set<uint32_t> &slots, const string &label) {
				HlslGate gate;
				gate.label = label;
				string condition;
				for (uint32_t s : slots) {
					const ConstantSlot &slot = m_gen.program.Constants().slots[s];
					const string read = SlotRead(slot.type, slot.offset, [this](uint32_t r) {
						m_rows.insert(r);
						return "k" + std::to_string(r);
					});
					condition += (condition.empty() ? "" : " && ") + std::format("{} != 0.0f", read);
					gate.offsets.push_back(slot.offset);
				}
				std::vector<HlslGate> &gates = m_gen.out.gates;
				if (std::none_of(gates.begin(), gates.end(), [&](const HlslGate &g) { return g.offsets == gate.offsets; })) {
					gates.push_back(std::move(gate));
				}
				return condition;
			}

			// Emits build() inside `[branch] if (condition)`. Variables it declares stay in the block, except closure and float
			// variables (DeclareClosure, FloatVar), which go before the outermost gate's branch. Implicit inputs first read in the
			// block are forgotten after it; lazy conditionals inside fuse only with each other (the block is id's).
			void Gated(NodeId id, const string &condition, const std::function<void()> &build) {
				string outer = std::move(body);
				body.clear();
				std::vector<string> decls;
				const bool outermost = m_gateDecls == nullptr;
				if (outermost) {
					m_gateDecls = &decls;
				}
				const std::map<string, string> implicit = m_implicit;
				const NodeId block = m_block;
				const int side = m_side;
				m_indent += "\t";
				m_block = id;
				m_side = 0;
				build();
				m_indent.pop_back();
				m_block = block;
				m_side = side;
				m_implicit = implicit;
				string inner = std::move(body);
				body = std::move(outer);
				if (outermost) {
					m_gateDecls = nullptr;
					for (const string &d : decls) {
						Line(d);
					}
				}
				Line(std::format("[branch] if ({})", condition));
				Line("{");
				body += inner;
				Line("}");
			}

			int Tree(const Input &in) {
				if (in.source == InputSource::Literal) {
					return -1; // the empty surface
				}
				return Tree(in.port.node);
			}

			int Tree(NodeId n) {
				if (m_tree[n] != -2) {
					return m_tree[n];
				}
				const int t = BuildTree(n);
				m_tree[n] = t;
				return t;
			}

			int BuildTree(NodeId n) {
				const Node &node = m_g.body.nodes[n];
				switch (node.cls) {
				case NodeClass::Closure: {
					STree t;
					t.k = STree::K::Closure;
					t.node = n;
					t.schema = node.def;
					t.kind = GetKindSchema(node.def).kind;
					t.label = "c" + std::to_string(n);
					const KindSchema &schema = GetKindSchema(node.def);
					for (uint32_t k = 0; k < schema.inputs.size() && k < node.inputCount; ++k) {
						const Input &in = In(n, k);
						t.staticGlint = t.staticGlint ||
							(schema.inputs[k].role == KindInputRole::Glint && in.source == InputSource::Literal && m_g.literals[in.literal].b);
					}
					if (!m_weightsOnly) {
						t.var = EmitClosure(n);
					}
					return Push(t);
				}
				case NodeClass::Mix: {
					const NodeDef &def = GetNodeDef(node.def);
					const uint32_t km = def.InputIndex("mix");
					const int bg = Tree(In(n, def.InputIndex("bg")));
					const int fg = Tree(In(n, def.InputIndex("fg")));
					const std::optional<string> mode = StaticString(n, def.InputIndex("mode"));
					const string w = FloatVar("sw", "MaterialsWeight01(" + Bcast(Raw(n, km), InType(n, km), BaseType::Float) + ")");
					if (mode && *mode == "parameter") {
						return Blend(n, bg, fg, w);
					}
					return MixOf(bg, fg, w, Identity(n, km));
				}
				case NodeClass::Weight: {
					const NodeDef &def = GetNodeDef(node.def);
					const uint32_t kw = def.InputIndex("weight");
					const uint32_t ki = def.InputIndex("in");
					// A runtime gate (D193 (b)): the weight first, then what it weighs inside a branch on the material constants that
					// zero it; closed, its closures keep weight 0 and are pruned.
					std::set<uint32_t> zero;
					if (In(n, ki).source == InputSource::Connection && Gateable(n, ki)) {
						ZeroSlots(n, kw, zero);
					}
					if (!zero.empty()) {
						const string w = FloatVar("sw", "MaterialsWeight01(" + Bcast(Raw(n, kw), InType(n, kw), BaseType::Float) + ")");
						GateShared(n, ki);
						const string condition = GateCondition(zero, node.name);
						int a = -1;
						Gated(n, condition, [&] { a = Tree(In(n, ki)); });
						if (a < 0) {
							return -1;
						}
						return Weight(a, w, Identity(n, kw), false);
					}
					const int a = Tree(In(n, ki));
					if (a < 0) {
						return -1;
					}
					const string w = FloatVar("sw", "MaterialsWeight01(" + Bcast(Raw(n, kw), InType(n, kw), BaseType::Float) + ")");
					return Weight(a, w, Identity(n, kw), false);
				}
				case NodeClass::Layer: {
					const NodeDef &def = GetNodeDef(node.def);
					const uint32_t kt = def.InputIndex("thickness");
					const int top = Tree(In(n, def.InputIndex("top")));
					const int base = Tree(In(n, def.InputIndex("base")));
					const Input &dk = In(n, def.InputIndex("darkening"));
					if (dk.source != InputSource::Literal || m_g.literals[dk.literal].f[0] != 1.0 || m_gen.slotOfLiteral.contains(dk.literal)) {
						m_gen.Report(Severity::Warning, n, "darkening other than 1: the normal form composes with darkening 1");
					}
					if (top < 0) {
						return base;
					}
					STree t;
					t.k = STree::K::Layer;
					t.a = top;
					t.b = base;
					t.w = m_weightsOnly ? string("0.0f") : FloatVar("th", "MaterialsThickness(" + Bcast(Raw(n, kt), InType(n, kt), BaseType::Float) + ")");
					return Push(t);
				}
				case NodeClass::External: {
					const ExternalDecl &decl = m_g.externals[node.external];
					const NodeDef &def = GetNodeDef(node.def);
					const uint32_t kd = def.InputIndex("default");
					const int fallback = kd != kInvalid ? Tree(In(n, kd)) : -1;
					const Binding *binding = node.external < m_gen.link.bindings.size() ? &m_gen.link.bindings[node.external] : nullptr;
					if (decl.type.base != BaseType::Surface || !binding || binding->State(m_slice) != BindingState::Bound) {
						return fallback;
					}
					const uint32_t slot = m_gen.Input(decl.name, HlslInputSource::Host, BaseType::Surface, false, false);
					const string var = "fs" + std::to_string(n), present = "fp" + std::to_string(n);
					Line(std::format("MaterialsClosure {} = MaterialsDefaultClosure();", var));
					Line(std::format("const bool {} = MaterialsHostFieldSurface(s, 0x{:08x}u, {}u, {});", present, HlslInputId(decl.name), slot, var));
					STree t;
					t.k = STree::K::Field;
					t.node = n;
					t.var = var;
					t.label = "f" + std::to_string(n);
					const int leaf = Push(t);
					const string w = FloatVar("sw", "(" + present + " ? 1.0f : 0.0f)");
					return MixOf(fallback, leaf, w, m_gen.Unique("u"));
				}
				case NodeClass::Custom: {
					// A custom surface node (OP7.2): a leaf like a field surface's, weighted by the function's presence. It has no
					// coverage slice (LS2 open): the weights-only trees (coverage) take the leaf as present, without the call.
					if (!m_g.customDefs[node.def].IsSurface()) {
						break;
					}
					STree t;
					t.k = STree::K::Field;
					t.node = n;
					t.label = "f" + std::to_string(n);
					if (m_weightsOnly) {
						return Push(t);
					}
					t.var = "cs" + std::to_string(n);
					for (const DeclaredClosure &c : m_g.customDefs[node.def].surface.closures) {
						t.staticGlint = t.staticGlint || c.glint;
					}
					const string present = EmitCustomSurface(n, t.var);
					const int leaf = Push(t);
					const string w = FloatVar("sw", "(" + present + " ? 1.0f : 0.0f)");
					return Weight(leaf, w, m_gen.Unique("u"), false);
				}
				case NodeClass::Value: {
					const NodeDef &def = GetNodeDef(node.def);
					if ((def.op == Op::Dot || def.op == Op::Constant) && node.inputCount > 0) {
						return Tree(In(n, 0));
					}
					if (def.op == Op::BrFoldMix) {
						Emit(n); // the loop builds the leaf (EmitFold)
						const auto it = m_foldTree.find(n);
						return it != m_foldTree.end() ? it->second : -1;
					}
					break;
				}
				case NodeClass::Extension:
					return EmitExtension(n);
				default: break;
				}
				m_gen.Report(Severity::Error, n, std::string("a surface from a ") + NodeClassName(node.cls) + " node");
				return -1;
			}

			// An extension node (OP8.1b): the compiler pushed it down to one leaf (MaterialCompiler.cpp PushExtension), so its
			// surface is a closure, a field or custom surface, or an extension node over one. The leaf is copied with the kind
			// appended to its registered extensions and its parameters in extensionParameters (record order; the kernel encodes them
			// with the kind's Encode), under ClosureExtensions' rule: none on a Fuzz closure, distinct kinds, two at most with the
			// static glint. A field or custom surface counts as a Slab.
			int EmitExtension(NodeId n) {
				const ExtensionSchema &schema = GetExtensionSchema(m_g.body.nodes[n].def);
				const int inner = Tree(In(n, 0));
				if (inner < 0) {
					return -1;
				}
				STree t = trees[inner];
				if (t.k != STree::K::Closure && t.k != STree::K::Field) {
					m_gen.Report(Severity::Error, n, "an extension node over a surface operator: the compiler pushes extensions to the leaves");
					return inner;
				}
				const uint32_t kind = static_cast<uint32_t>(schema.kind);
				const bool fuzz = t.k == STree::K::Closure && t.kind == ClosureKind::Fuzz;
				const bool taken = std::find(t.extensions.begin(), t.extensions.end(), kind) != t.extensions.end();
				if (fuzz || taken || t.extensions.size() + (t.staticGlint ? 1u : 0u) >= kMaxExtensionsPerClosure || !IsRegisteredKindId(kind)) {
					return inner; // the compiler warned (ResolveClosureExtensions)
				}
				const uint32_t k = static_cast<uint32_t>(t.extensions.size());
				uint32_t components = 0;
				bool gated = false;
				t.label = t.label + "+e" + std::to_string(n);
				if (!m_weightsOnly) {
					const string v = "ex" + std::to_string(n);
					DeclareClosure(v, t.var);
					const auto parameters = [&] {
						Line(std::format("{0}.extensions = ({0}.extensions & ~3u) | ({1}u << {2}u) | {3}u;", v, kind, 2u + 5u * k, k + 1u));
						struct Part {
							uint32_t index = 0;
							uint32_t order = 0;
						};
						std::vector<Part> parts;
						for (uint32_t i = 1; i < schema.inputs.size(); ++i) {
							parts.push_back({schema.inputs[i].recordIndex, i});
						}
						std::stable_sort(parts.begin(), parts.end(), [](const Part &a, const Part &b) { return a.index < b.index; });
						for (const Part &part : parts) {
							const KindSchemaInput &si = schema.inputs[part.order];
							const BaseType ty = si.type.base;
							string value = Bcast(Raw(n, part.order), InType(n, part.order), ty);
							if (IsFloatValued(ty)) {
								Value def = si.defaultValue;
								def.type = ty;
								value = std::format("MaterialsFinite({}, {})", value, LiteralText(def));
							}
							const uint32_t count = std::max(FloatComponents(ty), 1u);
							for (uint32_t comp = 0; comp < count; ++comp) {
								if (components >= 8) {
									m_gen.Report(Severity::Error, n, "an extension's parameters exceed eight components");
									break;
								}
								const string scalar = FloatComponents(ty) > 1 ? "(" + value + ")." + kSwizzle[comp] : Bcast(value, ty, BaseType::Float);
								Line(std::format("{}.extensionParameters[{}u * MATERIALS_EXTENSION_PARAMETER_VECTORS + {}u].{} = {};", v, k, components / 4,
												 kSwizzle[components % 4], scalar));
								++components;
							}
						}
					};
					// A runtime gate (D193 (b)): an extension that is absent at zero weight is left off where the material constants
					// zeroing its weight are zero, and its parameters are not evaluated.
					std::set<uint32_t> zero;
					const uint32_t kw = schema.InputIndex("weight");
					if (kw != kInvalid && KindOf(static_cast<ExtensionKind>(kind)).AbsentAtZeroWeight()) {
						bool gateable = true;
						for (uint32_t i = 1; i < schema.inputs.size() && i < m_g.body.nodes[n].inputCount; ++i) {
							gateable = gateable && Gateable(n, i);
						}
						if (gateable) {
							ZeroSlots(n, kw, zero);
						}
					}
					if (zero.empty()) {
						parameters();
					} else {
						for (uint32_t i = 1; i < schema.inputs.size() && i < m_g.body.nodes[n].inputCount; ++i) {
							GateShared(n, i);
						}
						Gated(n, GateCondition(zero, m_g.body.nodes[n].name), parameters);
						gated = true;
					}
					t.var = v;
				} else {
					for (uint32_t i = 1; i < schema.inputs.size(); ++i) {
						components += std::max(FloatComponents(schema.inputs[i].type.base), 1u);
					}
					components = std::min(components, 8u);
				}
				t.extensions.push_back(kind);
				t.extensionComponents.push_back(components);
				t.extensionGated.push_back(gated);
				return Push(t);
			}

			bool SameStructure(int a, int b) const {
				if (a < 0 || b < 0) {
					return a < 0 && b < 0;
				}
				const STree &x = trees[a], &y = trees[b];
				if (x.k != y.k) {
					return false;
				}
				if (x.extensions != y.extensions) {
					return false;
				}
				switch (x.k) {
				case STree::K::Closure: return x.schema == y.schema && x.kind == y.kind;
				case STree::K::Field:
				case STree::K::Merged: return false;
				case STree::K::Mix: return SameStructure(x.a, y.a) && SameStructure(x.b, y.b);
				case STree::K::Weight: return x.inverted == y.inverted && SameStructure(x.a, y.a);
				case STree::K::Layer: return SameStructure(x.a, y.a) && SameStructure(x.b, y.b);
				}
				return false;
			}

			// A Mix in Parameter mode: one structure with blended parameters (plan §3.5); different structures mix exactly.
			int Blend(NodeId n, int bg, int fg, const string &m) {
				if (bg < 0 && fg < 0) {
					return -1;
				}
				if (!SameStructure(bg, fg)) {
					m_gen.Report(Severity::Warning, n, "a parameter-mode mix over different structures: mixed exactly");
					return MixOf(bg, fg, m, m_gen.Unique("u"));
				}
				return Merge(n, bg, fg, m);
			}

			int Merge(NodeId n, int a, int b, const string &m) {
				if (a < 0) {
					return -1;
				}
				const STree x = trees[a], y = trees[b];
				const auto lerp = [&](const string &p, const string &q) { return FloatVar("sw", std::format("{} * (1.0f - {}) + {} * {}", p, m, q, m)); };
				STree t = x;
				switch (x.k) {
				case STree::K::Closure: {
					t.k = STree::K::Merged;
					t.label = x.label + "|" + y.label;
					if (m_weightsOnly) {
						return Push(t);
					}
					t.var = m_gen.Unique("cm");
					Line(std::format("MaterialsClosure {} = {};", t.var, x.var));
					Line(std::format("{}.normal = MaterialsBlendNormal({}.normal, {}.normal, {});", t.var, x.var, y.var, m));
					Line(std::format("{}.glint = lerp({}.glint, {}.glint, {});", t.var, x.var, y.var, m));
					// The glint coordinate as the parameters (equal coordinates stay exact); either side's coordinate flag.
					Line(std::format("{}.glintUv = lerp({}.glintUv, {}.glintUv, {});", t.var, x.var, y.var, m));
					Line(std::format("{}.glintGrad = lerp({}.glintGrad, {}.glintGrad, {});", t.var, x.var, y.var, m));
					Line(std::format("{}.flags |= {}.flags & MATERIALS_CLOSURE_GLINT_COORD;", t.var, y.var));
					if (!x.extensions.empty()) {
						// The registered extensions' parameters, as the glint's (the kernel encodes the blend).
						Line(std::format("[unroll] for (uint j{0} = 0; j{0} < 2u * MATERIALS_EXTENSION_PARAMETER_VECTORS; ++j{0}) {1}.extensionParameters[j{0}] = "
										 "lerp({2}.extensionParameters[j{0}], {3}.extensionParameters[j{0}], {4});",
										 n, t.var, x.var, y.var, m));
					}
					if (x.kind == ClosureKind::Slab || x.kind == ClosureKind::Fuzz) {
						t.pending = true;
						t.source = y.var;
						t.m = m;
					} else {
						for (const char *f : {"diffuseAlbedo", "f0", "f90", "roughness", "diffuseRoughness", "emission", "record"}) {
							Line(std::format("{0}.{3} = {1}.{3} * (1.0f - {4}) + {2}.{3} * {4};", t.var, x.var, y.var, f, m));
						}
						if (x.schema != kInvalid && ClosureRecordFloats(x.schema) > 4) {
							Line(std::format("{0}.record1 = {1}.record1 * (1.0f - {3}) + {2}.record1 * {3};", t.var, x.var, y.var, m));
						}
					}
					return Push(t);
				}
				case STree::K::Mix:
				case STree::K::Weight: {
					t.w = lerp(x.w, y.w);
					t.wid = x.wid == y.wid ? x.wid : m_gen.Unique("u");
					t.a = Merge(n, x.a, y.a, m);
					if (x.k == STree::K::Mix) {
						t.b = Merge(n, x.b, y.b, m);
					}
					return Push(t);
				}
				case STree::K::Layer: {
					t.w = m_weightsOnly ? string("0.0f") : lerp(x.w, y.w);
					t.a = Merge(n, x.a, y.a, m);
					t.b = x.b < 0 ? -1 : Merge(n, x.b, y.b, m);
					return Push(t);
				}
				default: break;
				}
				m_gen.Report(Severity::Error, n, "a parameter-mode mix the backend does not blend");
				return -1;
			}

			// Static flattening: closure slots with their weight, crossing and path; splits with their weight.
			void Flatten(int t, const string &w, const string &crossing, std::vector<HlslPathStep> &path, Flattened &f) {
				if (t < 0) {
					return;
				}
				const STree &n = trees[t];
				switch (n.k) {
				case STree::K::Closure:
				case STree::K::Field:
				case STree::K::Merged: f.leaves.push_back({t, w, crossing, path}); break;
				case STree::K::Weight: Flatten(n.a, FloatVar("w", std::format("{} * {}", w, n.inverted ? "(1.0f - " + n.w + ")" : n.w)), crossing, path, f); break;
				case STree::K::Mix: {
					const uint32_t s = static_cast<uint32_t>(f.splits.size());
					f.splits.push_back({SplitKind::Mix, w});
					path.push_back({s, 0});
					Flatten(n.a, FloatVar("w", std::format("{} * (1.0f - {})", w, n.w)), crossing, path, f);
					path.back().side = 1;
					Flatten(n.b, FloatVar("w", std::format("{} * {}", w, n.w)), crossing, path, f);
					path.pop_back();
					break;
				}
				case STree::K::Layer: {
					if (n.b < 0) {
						Flatten(n.a, w, n.w, path, f); // the base vanished: the top keeps the Layer's thickness
						break;
					}
					const uint32_t s = static_cast<uint32_t>(f.splits.size());
					f.splits.push_back({SplitKind::Layer, w});
					path.push_back({s, 0});
					Flatten(n.a, w, n.w, path, f);
					path.back().side = 1;
					Flatten(n.b, w, crossing, path, f);
					path.pop_back();
					break;
				}
				}
			}

			// N6: a weight value two co-present operators read (SlabNormalForm.cpp FindCorrelated).
			bool Correlated(int root) const {
				std::map<string, std::vector<std::vector<std::pair<int, uint8_t>>>> occurrences;
				std::vector<std::pair<int, uint8_t>> path;
				const std::function<void(int)> walk = [&](int id) {
					if (id < 0) {
						return;
					}
					const STree &n = trees[id];
					if (n.k == STree::K::Mix || n.k == STree::K::Weight) {
						occurrences[n.wid].push_back(path);
					}
					if (n.k != STree::K::Mix && n.k != STree::K::Weight && n.k != STree::K::Layer) {
						return;
					}
					path.push_back({id, 0});
					walk(n.a);
					path.back().second = 1;
					walk(n.b);
					path.pop_back();
				};
				walk(root);
				for (const auto &[value, list] : occurrences) {
					for (size_t i = 0; i < list.size(); ++i) {
						for (size_t j = i + 1; j < list.size(); ++j) {
							const auto &p = list[i], &q = list[j];
							size_t k = 0;
							while (k < p.size() && k < q.size() && p[k] == q[k]) {
								++k;
							}
							if (k == p.size() || k == q.size() || trees[p[k].first].k == STree::K::Layer) {
								return true;
							}
						}
					}
				}
				return false;
			}

			// C and U of the flattened form (SlabNormalForm.cpp Statistics): returns the variables of the root.
			std::pair<string, string> Statistics(const Flattened &f, bool occupied, const std::function<string(uint32_t)> &leafWeight,
												 const std::function<string(uint32_t)> &leafTransmittance) {
				const size_t closures = f.leaves.size();
				if (closures == 0) {
					return {"0.0f", "0.0f.xxx"};
				}
				const size_t total = closures + f.splits.size();
				std::vector<int> parent(total, -1);
				std::vector<std::array<int, 2>> child(total, {-1, -1});
				for (size_t i = 0; i < closures; ++i) {
					const auto &p = f.leaves[i].path;
					for (size_t k = 0; k < p.size(); ++k) {
						const int node = static_cast<int>(closures + p[k].split);
						const int next = k + 1 < p.size() ? static_cast<int>(closures + p[k + 1].split) : static_cast<int>(i);
						child[node][p[k].side] = next;
						parent[next] = node;
					}
				}
				const auto weight = [&](int node) { return static_cast<size_t>(node) < closures ? leafWeight(static_cast<uint32_t>(node)) : f.splits[node - closures].second; };
				const auto fraction = [&](int node) {
					return parent[node] < 0 ? "saturate(" + weight(node) + ")" : std::format("MaterialsFraction({}, {})", weight(node), weight(parent[node]));
				};
				const std::function<std::pair<string, string>(int)> stats = [&](int node) -> std::pair<string, string> {
					if (static_cast<size_t>(node) < closures) {
						return {"1.0f", occupied ? leafTransmittance(static_cast<uint32_t>(node)) : string("0.0f.xxx")};
					}
					const int a = child[node][0], b = child[node][1];
					std::pair<string, string> sa = a >= 0 ? stats(a) : std::pair<string, string>{"0.0f", "0.0f.xxx"};
					std::pair<string, string> sb = b >= 0 ? stats(b) : std::pair<string, string>{"0.0f", "0.0f.xxx"};
					const string fa = a >= 0 ? FloatVar("fr", fraction(a)) : string("0.0f");
					const string fb = b >= 0 ? FloatVar("fr", fraction(b)) : string("0.0f");
					const string ca = FloatVar("cc", sa.first + " * " + fa), cb = FloatVar("cc", sb.first + " * " + fb);
					const string ua = m_gen.Unique("uu"), ub = m_gen.Unique("uu");
					Line(std::format("const float3 {} = {} * {};", ua, sa.second, fa));
					Line(std::format("const float3 {} = {} * {};", ub, sb.second, fb));
					const string c = m_gen.Unique("cc"), u = m_gen.Unique("uu");
					if (f.splits[node - closures].first == SplitKind::Mix) {
						Line(std::format("const float {} = {} + {};", c, ca, cb));
						Line(std::format("const float3 {} = {} + {};", u, ua, ub));
					} else {
						Line(std::format("const float {} = {} + {} * (1.0f - {});", c, ca, cb, ca));
						Line(std::format("const float3 {} = {} * (1.0f - {}) + {} * (1.0f - {}) + {} * {};", u, ua, cb, ub, ca, ua, ub));
					}
					return {c, u};
				};
				const int root = f.leaves[0].path.empty() ? 0 : static_cast<int>(closures + f.leaves[0].path[0].split);
				const std::pair<string, string> s = stats(root);
				const string fr = FloatVar("fr", fraction(root));
				const string c = FloatVar("cc", s.first + " * " + fr);
				const string u = m_gen.Unique("uu");
				Line(std::format("const float3 {} = {} * {};", u, s.second, fr));
				return {c, u};
			}

			Gen &m_gen;
			const MaterialGraph &m_g;
			Slice m_slice;
			bool m_weightsOnly;
			std::vector<std::vector<string>> m_val;
			std::vector<std::vector<std::array<string, 2>>> m_grad;
			std::vector<bool> m_done;
			std::vector<int> m_tree;
			std::set<uint32_t> m_rows;
			std::map<string, string> m_implicit;
			string m_indent; // inside lazy conditionals' blocks
			uint32_t m_index;		   // this function's entry in Gen::record and Gen::previous
			NodeId m_block = kInvalid; // the lazy block being emitted (its branch's first conditional) and its side
			int m_side = -1;
			std::map<NodeId, NodeId> m_alias; // a fused conditional -> the first conditional of its branch
			std::map<NodeId, int> m_foldTree;  // a parameter fold's leaf (EmitFold)
			std::vector<string> *m_gateDecls = nullptr; // inside a gate's block: the outermost gate's declarations (Gated)
			std::vector<bool> m_underBlend;			   // per node: beneath a Parameter-mode Mix (UnderBlend; computed once)
		};

		string Signature(const char *ret, const char *name) {
			return std::format("\t{} {}(MaterialsHostSample s, MaterialsInstanceRow row)\n\t{{\n", ret, name);
		}

		uint32_t SliceRequirements(const Program &p, const char *name) {
			const ProgramSlice *s = p.FindSlice(name);
			return s && s->present ? s->requirements.bits : 0u;
		}

		// The generated surface's shape as a NormalForm (weights 1, no parameters but the kind): what the kernel's form is.
		NormalForm SlotShape(const HlslSurfaceLayout &layout) {
			NormalForm f;
			for (const HlslClosureSlot &slot : layout.closures) {
				NormalFormClosure c;
				c.parameters.kind = slot.kind;
				c.weight = 1.0;
				for (const HlslPathStep &step : slot.path) {
					c.path.push_back({step.split, step.side});
				}
				f.closures.push_back(std::move(c));
			}
			for (SplitKind k : layout.splits) {
				f.splits.push_back({k, 1.0});
			}
			return f;
		}

		// Whether the plans made for `fitShape` name the generated form's nodes: the same closures (kinds, paths) and splits.
		bool SameFitShape(const NormalForm &a, const NormalForm &b) {
			if (a.closures.size() != b.closures.size() || a.splits.size() != b.splits.size()) {
				return false;
			}
			for (size_t s = 0; s < a.splits.size(); ++s) {
				if (a.splits[s].kind != b.splits[s].kind) {
					return false;
				}
			}
			for (size_t i = 0; i < a.closures.size(); ++i) {
				const NormalFormClosure &x = a.closures[i], &y = b.closures[i];
				if (x.parameters.kind != y.parameters.kind || x.path.size() != y.path.size()) {
					return false;
				}
				for (size_t k = 0; k < x.path.size(); ++k) {
					if (x.path[k].split != y.path[k].split || x.path[k].side != y.path[k].side) {
						return false;
					}
				}
			}
			return true;
		}

		uint32_t FitOpWord(const FitOp &op) { return static_cast<uint32_t>(op.kind) | (op.first << 8) | (op.second << 16); }

		uint32_t SinkCount(const FitPlan &plan) {
			return static_cast<uint32_t>(std::count_if(plan.ops.begin(), plan.ops.end(), [](const FitOp &op) { return op.kind == FitOpKind::Sink; }));
		}

	} // namespace

	// One generation pass. The first records each function's lazy conditionals (record); the second fuses the siblings with equal
	// conditions that record names (previous).
	static GeneratedProgram GenerateProgramPass(const Program &program, const ProviderRegistry &registry, LazyRecord *record, const LazyRecord *previous) {
		GeneratedProgram out;
		out.program = program.hash;
		out.key = ProgramSourceKey(program.hash);
		out.fileName = ProgramSourceFileName(program.hash);
		out.includePath = std::string(kProgramsIncludePrefix) + out.fileName;
		out.ns = "mp_" + Hex16(out.key);
		Gen gen(program, registry, out);
		gen.record = record;
		gen.previous = previous;
		const MaterialGraph &g = program.canonical;
		const MaterialOutputs &o = g.outputs;
		string functions;

		// The displacement slice first (OP6.4), so its samples, inputs and matrices take the lowest ids: with the compiler's
		// displacement-first order, two programs with the same displacement subgraph generate the same EvaluateDisplacement
		// text. A program without displacement output generates it in place, as before.
		uint32_t displacementComponents = 0;
		string displacementFunction;
		const auto generateDisplacement = [&] {
			Fn fn(gen, Slice::Displacement, true);
			string value = "0.0f.xxxx";
			if (o.displacement.Valid()) {
				const BaseType t = fn.PortType(o.displacement);
				displacementComponents = FloatComponents(t);
				value = Bcast(std::format("MaterialsFinite({}, {})", fn.Port(o.displacement), Zero(t)), t, BaseType::Vector4);
			}
			displacementFunction = Signature("float4", "EvaluateDisplacement") + fn.Text() + "\t\treturn " + value + ";\n\t}\n\n";
			// The slice's key: its function's text, which names only the host interface, the row and literal offsets and ids, so
			// two programs with equal text displace alike and share one displacement case.
			if (o.displacement.Valid()) {
				const char tag[] = "materials-displacement";
				out.displacementKey = Fnv64(Fnv64(1469598103934665603ull, tag, sizeof(tag) - 1), displacementFunction.data(), displacementFunction.size());
				out.displacementKey += out.displacementKey == 0u ? 1u : 0u;
			}
		};
		if (o.displacement.Valid()) generateDisplacement();

		// The surface slice: the normal form in registers.
		Flattened surfaceForm;
		{
			Fn fn(gen, Slice::Surface, false);
			int root = -1;
			if (o.surface.Valid()) {
				root = fn.Tree(o.surface.node);
			}
			if (fn.Correlated(root)) {
				gen.Report(Severity::Error, kInvalid, "a weight two co-present operators read (Materials_Normal_Form.md N6): the backend does not expand it yet");
			}
			std::vector<HlslPathStep> path;
			fn.Flatten(root, "1.0f", "(-1.0f)", path, surfaceForm);
			uint32_t merges = 0;
			for (uint32_t i = 0; i < surfaceForm.leaves.size(); ++i) {
				const Flattened::Leaf &leaf = surfaceForm.leaves[i];
				const STree &t = fn.trees[leaf.tree];
				HlslClosureSlot slot;
				slot.label = t.label;
				slot.node = t.node;
				slot.kind = t.k == STree::K::Field ? ClosureKind::Slab : t.kind;
				slot.field = t.k == STree::K::Field;
				if (!slot.field && IsRegisteredKindId(static_cast<uint32_t>(slot.kind)) && t.schema != kInvalid) {
					slot.recordComponents = std::min(ClosureRecordFloats(t.schema), 8u);
				}
				for (size_t e = 0; e < t.extensions.size(); ++e) {
					slot.extensions.push_back(static_cast<ExtensionKind>(t.extensions[e]));
					slot.extensionGated.push_back(e < t.extensionGated.size() && t.extensionGated[e]);
					slot.extensionComponents.push_back(t.extensionComponents[e]);
				}
				slot.path = leaf.path;
				out.surface.closures.push_back(slot);
				fn.Line(std::format("o.closures[{}] = {};", i, t.var));
				fn.Line(std::format("o.closures[{}].weight = {};", i, leaf.weight));
				fn.Line(std::format("o.closures[{}].crossing = {};", i, leaf.crossing));
				if (t.pending) {
					fn.Line(std::format("o.mergeSources[{}] = {};", merges, t.source));
					fn.Line(std::format("o.mergeWeights[{}] = {};", merges, t.m));
					out.surface.merges.push_back({i, merges, t.label});
					++merges;
				} else {
					fn.Line(std::format("MaterialsApplyFormRules(o.closures[{}]);", i));
				}
			}
			for (uint32_t s = 0; s < surfaceForm.splits.size(); ++s) {
				out.surface.splits.push_back(surfaceForm.splits[s].first);
				fn.Line(std::format("o.splitWeights[{}] = {};", s, surfaceForm.splits[s].second));
			}
			const auto [c, u] = fn.Statistics(
				surfaceForm, true, [&](uint32_t i) { return std::format("o.closures[{}].weight", i); },
				[&](uint32_t i) { return std::format("MaterialsKindLeafTransmittance(o.closures[{}])", i); });
			fn.Line("o.coverage = " + c + ";");
			fn.Line("o.occupied = " + u + ";");
			if (o.occlusion.Valid()) {
				fn.Line(std::format("o.occlusion = MaterialsFinite({}, 1.0f);", Bcast(fn.Port(o.occlusion), fn.PortType(o.occlusion), BaseType::Float)));
			} else {
				fn.Line("o.occlusion = 1.0f;");
			}
			functions += Signature("Surface", "EvaluateSurface") + "\t\tSurface o = (Surface)0;\n" + fn.Text() + "\t\treturn o;\n\t}\n\n";
		}

		// SurfaceLite: the surface slice; its one-closure fit is the kernel's (materialKernel.hlsli, plan kFitPresetCount).
		functions += Signature("Surface", "EvaluateSurfaceLite") + "\t\treturn EvaluateSurface(s, row);\n\t}\n\n";

		// The fit plans the kernel runs. The compiler's are made for fitShape; the generated form must have that shape for
		// their node ids to hold. Where it does not (a field surface's select, a slot the compile pruned), the presets are
		// planned again on the generated shape, without fitShape's normal and glint annotations, and the overlay plans dropped.
		if (program.fitted) {
			const NormalForm slots = SlotShape(out.surface);
			const bool same = SameFitShape(slots, program.fitShape);
			if (!same) {
				gen.Report(Severity::Warning, kInvalid,
						   std::format("the generated surface ({} closures, {} splits) is not the fit's shape ({} closures, {} splits): the presets are "
									   "planned again on the generated shape and the overlay plans dropped",
									   slots.closures.size(), slots.splits.size(), program.fitShape.closures.size(), program.fitShape.splits.size()));
			}
			out.fitReplanned = !same;
			for (const ProgramFit &pf : program.fits) {
				out.fitPresets.push_back(pf.preset);
				out.fitPlans.push_back(same ? pf.plan : PlanFit(slots, pf.budget));
			}
			out.fitPlans.push_back(same ? program.surfaceLite.plan : PlanFit(slots, kSurfaceLiteBudget));
			if (same) {
				for (const ProgramOverlayFit &of : program.overlayFits) {
					const auto preset = std::find(out.fitPresets.begin(), out.fitPresets.end(), of.preset);
					out.overlayPlans.push_back({of.source, of.op, static_cast<uint32_t>(preset - out.fitPresets.begin()), of.plan});
				}
			}
			for (const FitPlan &plan : out.fitPlans) {
				out.formSinks = std::max(out.formSinks, SinkCount(plan));
			}
			for (const HlslOverlayPlan &plan : out.overlayPlans) {
				out.overlaySinks = std::max(out.overlaySinks, SinkCount(plan.plan));
			}
		}

		// Coverage: the coverage output, else the root coverage from the surface's weights alone.
		{
			Fn fn(gen, Slice::Coverage, true);
			string value;
			if (o.coverage.Valid()) {
				value = std::format("MaterialsFinite({}, 1.0f)", Bcast(fn.Port(o.coverage), fn.PortType(o.coverage), BaseType::Float));
			} else {
				Flattened f;
				const int root = o.surface.Valid() ? fn.Tree(o.surface.node) : -1;
				std::vector<HlslPathStep> path;
				fn.Flatten(root, "1.0f", "(-1.0f)", path, f);
				value = fn.Statistics(f, false, [&](uint32_t i) { return f.leaves[i].weight; }, [](uint32_t) { return string("0.0f.xxx"); }).first;
			}
			functions += Signature("float", "EvaluateCoverage") + fn.Text() + "\t\treturn " + value + ";\n\t}\n\n";
		}
		{
			Fn fn(gen, Slice::Coverage, true);
			const string value = o.alphaCutoff.Valid() ? Bcast(fn.Port(o.alphaCutoff), fn.PortType(o.alphaCutoff), BaseType::Float) : string("0.5f");
			functions += Signature("float", "EvaluateAlphaCutoff") + fn.Text() + "\t\treturn " + value + ";\n\t}\n\n";
		}
		if (!o.displacement.Valid()) generateDisplacement();
		functions += displacementFunction;
		{
			Fn fn(gen, Slice::Surface, true);
			const string value =
				o.occlusion.Valid() ? std::format("MaterialsFinite({}, 1.0f)", Bcast(fn.Port(o.occlusion), fn.PortType(o.occlusion), BaseType::Float)) : string("1.0f");
			functions += Signature("float", "EvaluateOcclusion") + fn.Text() + "\t\treturn " + value + ";\n\t}\n\n";
		}
		string blendSwitch;
		for (uint32_t b = 0; b < o.blend.size(); ++b) {
			const BlendExport &e = o.blend[b];
			Fn fn(gen, Slice::Surface, true);
			string value = "0.0f.xxxx";
			BaseType t = BaseType::Invalid;
			if (e.port.Valid()) {
				t = fn.PortType(e.port);
				if (IsFloatVector(t) && FloatComponents(t) > 1) {
					value = Bcast(fn.Port(e.port), t, BaseType::Vector4);
				} else if (Emitted(t) && !IsMatrix(t)) {
					value = "float4(" + Bcast(fn.Port(e.port), t, BaseType::Float) + ", 0.0f, 0.0f, 0.0f)";
				} else {
					gen.Report(Severity::Warning, kInvalid, "blend export " + e.name + " is not a float or vector: 0");
				}
			}
			out.blends.push_back(e.name);
			out.blendTypes.push_back(t);
			// A blend export is a boundary value (language reference §2.4): a non-finite component is 0, as in the reference.
			functions += Signature("float4", ("EvaluateBlend" + std::to_string(b)).c_str()) + fn.Text() + "\t\treturn MaterialsFinite(" + value +
			             ", 0.0f.xxxx);\n\t}\n\n";
			blendSwitch += std::format("\t\tif (index == {}u) {{ return EvaluateBlend{}(s, row); }}\n", b, b);
		}
		functions += "\tfloat4 EvaluateBlend(MaterialsHostSample s, MaterialsInstanceRow row, uint index)\n\t{\n" + blendSwitch + "\t\treturn 0.0f.xxxx;\n\t}\n";

		// Metadata.
		out.requirementsSurface = SliceRequirements(program, "surface");
		out.requirementsCoverage = SliceRequirements(program, "coverage");
		out.requirementsDisplacement = SliceRequirements(program, "displacement");
		out.requirementsOcclusion = SliceRequirements(program, "occlusion");
		out.requirements = out.requirementsSurface | out.requirementsCoverage | out.requirementsDisplacement | out.requirementsOcclusion;
		for (const ProgramSlice &s : program.slices) {
			if (s.present) {
				out.requirements |= s.requirements.bits;
			}
		}
		if (const ProgramSlice *d = program.FindSlice("displacement"); d && d->present) {
			out.displacementRoles = d->roles;
			out.displacementInputs = d->providers;
			std::vector<uint32_t> sets;
			for (const std::string &name : d->providers) {
				if (name.size() > 2 && name.size() < 6 && name.compare(0, 2, "uv") == 0 &&
					std::all_of(name.begin() + 2, name.end(), [](char c) { return c >= '0' && c <= '9'; })) {
					sets.push_back(static_cast<uint32_t>(std::stoul(name.substr(2))));
				}
			}
			out.displacementUvSet = sets.size() == 1 ? sets.front() : kInvalid;
			out.displacementUvSets = static_cast<uint32_t>(sets.size());
		}
		out.includes = gen.includes;

		const uint32_t closures = static_cast<uint32_t>(out.surface.closures.size());
		const uint32_t splits = static_cast<uint32_t>(out.surface.splits.size());
		const uint32_t merges = static_cast<uint32_t>(out.surface.merges.size());
		uint32_t maxPath = 0;
		for (const HlslClosureSlot &c : out.surface.closures) {
			maxPath = std::max(maxPath, static_cast<uint32_t>(c.path.size()));
		}
		string guard = "MATERIALS_PROGRAM_" + Hex16(out.key);
		string s;
		s += std::string(kProgramSourceHeader) + std::to_string(kHlslGeneratorVersion) + ") for program " + program.hash.Hex() +
			 ". Do not edit: the file is named by its content key and never rewritten (docs/material/Materials_Codegen.md).\n";
		// No material or graph name: materials sharing the program share the file, whichever of them compiled first.
		s += "#ifndef " + guard + "\n#define " + guard + "\n\n";
		s += "#include \"MaterialsShaders/include/materialProgram.hlsli\"\n";
		for (const string &inc : gen.includes) {
			s += "#include \"" + inc + "\"\n";
		}
		if (out.notesDefaults) {
			// A host that shows the provider defaults view defines it before the program (materialProgramEvaluation.hlsli).
			s += "#ifndef MATERIALS_PROGRAM_NOTE_DEFAULT\n#define MATERIALS_PROGRAM_NOTE_DEFAULT()\n#endif\n";
		}
		// The kernel's form capacity (materialKernel.hlsli; preprocessor values, since the surface files size arrays and test them).
		s += std::format("\n#define {}_FORM_CLOSURES {}\n#define {}_FORM_SINKS {}\n", out.ns, std::max(closures, 1u), out.ns, out.formSinks);
		bool extensions = false;
		for (const HlslClosureSlot &c : out.surface.closures) {
			extensions = extensions || !c.extensions.empty();
		}
		if (extensions) {
			// Its closures carry registered extensions: the kernel encodes them (materialKernel.hlsli MATERIALS_KERNEL_PROGRAM_EXTENSIONS).
			s += std::format("#define {}_EXTENSIONS 1\n", out.ns);
		}
		s += "\nnamespace " + out.ns + "\n{\n";
		const auto constant = [&](const char *name, uint64_t value) { s += std::format("\tstatic const uint {} = 0x{:x}u;\n", name, value); };
		constant("kRequirementsSurface", out.requirementsSurface);
		constant("kRequirementsCoverage", out.requirementsCoverage);
		constant("kRequirementsDisplacement", out.requirementsDisplacement);
		constant("kRequirementsOcclusion", out.requirementsOcclusion);
		constant("kRequirements", out.requirements);
		constant("kInputCount", out.inputs.size());
		constant("kMatrixCount", out.matrices.size());
		constant("kSampleCount", out.samples.size());
		constant("kStreamCount", out.streams.size());
		constant("kRoleCount", program.roles.size());
		constant("kConstantBlockSize", program.Constants().size);
		constant("kClosureCount", closures);
		constant("kSplitCount", splits);
		constant("kMergeCount", merges);
		constant("kBlendCount", o.blend.size());
		constant("kAlphaMode", static_cast<uint32_t>(program.alphaMode));
		constant("kTwoSided", program.twoSided ? 1 : 0);
		constant("kCoverageClass", static_cast<uint32_t>(program.coverage.cls));
		constant("kDisplacementComponents", displacementComponents);
		constant("kMaxPath", maxPath);
		const auto array = [&](const char *name, const std::vector<uint32_t> &values) {
			s += std::format("\tstatic const uint {}[{}] = {{ ", name, std::max<size_t>(values.size(), 1));
			if (values.empty()) {
				s += "0u";
			}
			for (size_t i = 0; i < values.size(); ++i) {
				s += std::format("{}{}u", i ? ", " : "", values[i]);
			}
			s += " };\n";
		};
		std::vector<uint32_t> kinds, pathLengths, paths, splitKinds, recordComponents;
		for (const HlslClosureSlot &c : out.surface.closures) {
			kinds.push_back(static_cast<uint32_t>(c.kind));
			recordComponents.push_back(c.recordComponents);
			pathLengths.push_back(static_cast<uint32_t>(c.path.size()));
			for (uint32_t k = 0; k < std::max(maxPath, 1u); ++k) {
				paths.push_back(k < c.path.size() ? (c.path[k].split << 1) | c.path[k].side : 0u);
			}
		}
		for (SplitKind k : out.surface.splits) {
			splitKinds.push_back(static_cast<uint32_t>(k));
		}
		array("kClosureKinds", kinds);
		array("kClosurePathLength", pathLengths);
		s += "\t// A registered kind's record inputs in Surface::closures[i].record (then record1), in floats: the kernel encodes them\n"
			 "\t// (SlabRegisteredClosureKindEncodeRecord).\n";
		array("kClosureRecordComponents", recordComponents);
		if (extensions) {
			std::vector<uint32_t> extensionComponents;
			for (const HlslClosureSlot &c : out.surface.closures) {
				for (size_t k = 0; k < 2; ++k) {
					extensionComponents.push_back(k < c.extensionComponents.size() ? c.extensionComponents[k] : 0u);
				}
			}
			s += "\t// Closure i's registered extension k's parameters in floats, at [i * 2 + k]: the kernel encodes them (SlabRegisteredExtensionKindEncode).\n";
			array("kClosureExtensionComponents", extensionComponents);
		}
		s += "\t// Closure i's path: kClosurePaths[i * max(kMaxPath, 1) + k] = split << 1 | side, root first.\n";
		array("kClosurePaths", paths);
		array("kSplitKinds", splitKinds);
		{
			std::vector<uint32_t> targets;
			for (const HlslMerge &m : out.surface.merges) {
				targets.push_back(m.target);
			}
			s += "\t// Merge m's target closure slot (Surface::mergeSources[m] waits for the kernel's fit step).\n";
			array("kMergeTargets", targets);
		}

		// The fit plans (OP4; Materials_Surface_Gpu.md §4): op words kind | first << 8 | second << 16 on the generated form's node ids.
		std::vector<uint32_t> planStart{0}, ops;
		const auto addPlan = [&](const FitPlan &plan) {
			for (const FitOp &op : plan.ops) {
				ops.push_back(FitOpWord(op));
			}
			planStart.push_back(static_cast<uint32_t>(ops.size()));
		};
		s += "\n\t// Fit plans: plan p's ops are kFitOps[kFitPlanStart[p] .. kFitPlanStart[p + 1]); p < kFitPresetCount is a budget preset\n";
		s += "\t// (";
		for (size_t p = 0; p < out.fitPresets.size(); ++p) {
			s += std::format("{}{} {}", p ? ", " : "", p, out.fitPresets[p]);
		}
		s += std::format("{}), p = kFitPresetCount is SurfaceLite's (one closure). The node ids: closure i is i, split s is kClosureCount + s.\n",
						 out.fitPresets.empty() ? "none" : "");
		for (const FitPlan &plan : out.fitPlans) {
			addPlan(plan);
		}
		constant("kFitPresetCount", out.fitPresets.size());
		constant("kFitPlanCount", out.fitPlans.size()); // kFitPresetCount + 1, or 0 for a program that is not fitted
		array("kFitPlanStart", planStart);
		array("kFitOps", ops);
		s += "\n\t// The in-register normal form (Materials_Normal_Form.md). Merges: a Parameter-mode Mix of two Slab or Fuzz closures whose\n";
		s += "\t// merge (SlabFit.h MergeClosures) is the kernel's fit step: the closure keeps its own parameters, the source and weight wait here.\n";
		s += "\tstruct Surface\n\t{\n";
		s += std::format("\t\tMaterialsClosure closures[{}];\n", std::max(closures, 1u));
		s += std::format("\t\tMaterialsClosure mergeSources[{}];\n", std::max(merges, 1u));
		s += std::format("\t\tfloat mergeWeights[{}];\n", std::max(merges, 1u));
		s += std::format("\t\tfloat splitWeights[{}];\n", std::max(splits, 1u));
		s += "\t\tfloat coverage;  // C: the root coverage\n\t\tfloat3 occupied; // U = C T: the occupied transmittance at normal incidence\n";
		s += "\t\tfloat occlusion;\n\t};\n\n";
		// Footprint feedback (MaterialFeedback.h): the bases' footprints, which the kernel reports once each (materialFootprint.hlsli).
		{
			out.feedback = AnalyzeFeedback(program, gen.link);
			string body;
			uint32_t bases = 0;
			for (uint32_t b = 0; b < out.feedback.bases.size(); ++b) {
				const FeedbackBase &base = out.feedback.bases[b];
				uint32_t slot = kInvalid;
				for (uint32_t i = 0; i < out.inputs.size(); ++i) {
					if (out.inputs[i].name == base.declaration && !out.inputs[i].implicit) {
						slot = i;
					}
				}
				if (slot == kInvalid) {
					continue; // read through a path the backend folded away: no role samples it
				}
				const HlslInput &in = out.inputs[slot];
				// A stream's host answers false where the sample's mesh lacks it (OP8.3). Views and function providers have no
				// input by their name, so they are no base here.
				const string condition = std::format("MaterialsHostInput(s, {}u, 0x{:08x}u, {}u, q, qx, qy)", static_cast<uint32_t>(in.source), in.id, slot);
				body += std::format("\t\tif (base == {}u) {{ float4 q, qx, qy; if ({}) {{ return MaterialsFootprintLog2{}(qx, qy); }} }}\n", b, condition,
									base.components == 3 ? "Planes" : "Uv");
				bases = b + 1u;
			}
			constant("kFeedbackBaseCount", bases);
			functions += "\t// The log2 screen footprint of feedback base `base` (MaterialFeedback.h); MATERIALS_FOOTPRINT_NONE when it has none here.\n";
			functions += "\tfloat FeedbackFootprint(MaterialsHostSample s, MaterialsInstanceRow row, uint base)\n\t{\n" + body +
						 "\t\treturn MATERIALS_FOOTPRINT_NONE;\n\t}\n\n";
		}
		s += functions;
		s += "}\n\n#endif\n";
		out.source = std::move(s);
		out.ok = !HasErrors(out.diagnostics);
		return out;
	}

	GeneratedProgram GenerateProgramHlsl(const Program &program, const ProviderRegistry &registry, const HlslOptions &) {
		// Fused branches (Materials_Codegen.md §3 "Conditionals"): which lazy conditionals a function emits, and where, is known
		// once it is generated. A second pass runs only when some function has two in one block with the same condition.
		LazyRecord record;
		GeneratedProgram first = GenerateProgramPass(program, registry, &record, nullptr);
		bool fusible = false;
		for (const std::vector<LazyPlace> &places : record) {
			for (size_t i = 0; i < places.size() && !fusible; ++i) {
				for (size_t j = i + 1; j < places.size() && !fusible; ++j) {
					const LazyPlace &a = places[i], &b = places[j];
					fusible = a.block == b.block && a.side == b.side && a.condition == b.condition;
				}
			}
		}
		GeneratedProgram out = fusible ? GenerateProgramPass(program, registry, nullptr, &record) : first;
		// The bound providers' resource sets (OP8.2): what a pass running the program declares beside the program host's.
		for (const auto &[name, version] : program.providerVersions) {
			if (const std::shared_ptr<const ProviderRegistration> p = registry.Find(name)) {
				out.resources.insert(out.resources.end(), p->resources.begin(), p->resources.end());
			}
		}
		std::sort(out.resources.begin(), out.resources.end());
		out.resources.erase(std::unique(out.resources.begin(), out.resources.end()), out.resources.end());
		out.transmits = std::any_of(out.surface.closures.begin(), out.surface.closures.end(), [&](const HlslClosureSlot &slot) {
			if (slot.field || (slot.kind != ClosureKind::Slab && KindOf(slot.kind).Transmits())) return true;
			for (size_t e = 0; e < slot.extensions.size(); ++e) {
				if (KindOf(slot.extensions[e]).Interface() == ExtensionInterface::Interior) return true;
			}
			return false;
		});
		return out;
	}

} // namespace slab::mg
