#include "SlabCore/MaterialGraphSerial.h"

#include <cstring>
#include <format>
#include <stdexcept>

#include "SlabCore/MaterialNodeDefs.h"

namespace slab::mg {

	namespace {
		constexpr uint32_t kMagic = 0x474d5242u; // "BRMG"

		class Writer {
		  public:
			std::string bytes;
			void U8(uint8_t v) { bytes.push_back(static_cast<char>(v)); }
			void U32(uint32_t v) { Raw(&v, sizeof(v)); }
			void I32(int32_t v) { Raw(&v, sizeof(v)); }
			void F64(double v) { Raw(&v, sizeof(v)); }
			void Str(std::string_view s) {
				U32(static_cast<uint32_t>(s.size()));
				bytes.append(s.data(), s.size());
			}

		  private:
			void Raw(const void* data, size_t size) { bytes.append(static_cast<const char*>(data), size); }
		};

		class Reader {
		  public:
			explicit Reader(std::string_view bytes) : m_bytes(bytes) {}
			uint8_t U8() {
				Need(1);
				return static_cast<uint8_t>(m_bytes[m_at++]);
			}
			uint32_t U32() { return Raw<uint32_t>(); }
			int32_t I32() { return Raw<int32_t>(); }
			double F64() { return Raw<double>(); }
			std::string Str() {
				const uint32_t size = U32();
				Need(size);
				std::string s(m_bytes.substr(m_at, size));
				m_at += size;
				return s;
			}
			// A count read before a list: bounded by the bytes left, so a damaged count fails instead of allocating.
			uint32_t Count() {
				const uint32_t n = U32();
				if (n > m_bytes.size() - m_at) throw std::runtime_error("a list longer than the bytes left");
				return n;
			}
			bool AtEnd() const { return m_at == m_bytes.size(); }

		  private:
			template <class T> T Raw() {
				Need(sizeof(T));
				T v;
				std::memcpy(&v, m_bytes.data() + m_at, sizeof(T));
				m_at += sizeof(T);
				return v;
			}
			void Need(size_t n) const {
				if (m_bytes.size() - m_at < n) throw std::runtime_error("the bytes end early");
			}
			std::string_view m_bytes;
			size_t m_at = 0;
		};

		void WriteType(Writer& w, ValueType t) {
			w.U8(static_cast<uint8_t>(t.base));
			w.U8(static_cast<uint8_t>(t.space));
		}
		ValueType ReadType(Reader& r) {
			ValueType t;
			t.base = static_cast<BaseType>(r.U8());
			t.space = static_cast<Space>(r.U8());
			if (t.base > BaseType::Invalid) throw std::runtime_error("a type out of range");
			return t;
		}

		void WriteValue(Writer& w, const Value& v) {
			w.U8(static_cast<uint8_t>(v.type));
			const uint32_t components = FloatComponents(v.type);
			for (uint32_t i = 0; i < components; ++i) w.F64(v.f[i]);
			w.I32(v.i);
			w.U8(v.b ? 1u : 0u);
			w.Str(v.s);
		}
		Value ReadValue(Reader& r) {
			Value v;
			v.type = static_cast<BaseType>(r.U8());
			if (v.type > BaseType::Invalid) throw std::runtime_error("a value type out of range");
			const uint32_t components = FloatComponents(v.type);
			for (uint32_t i = 0; i < components; ++i) v.f[i] = r.F64();
			v.i = r.I32();
			v.b = r.U8() != 0u;
			v.s = r.Str();
			return v;
		}

		void WritePort(Writer& w, Port p) {
			w.U32(p.node);
			w.U32(p.output);
		}
		Port ReadPort(Reader& r) {
			Port p;
			p.node = r.U32();
			p.output = r.U32();
			return p;
		}

		// A node's definition by name (the header): empty for kInvalid.
		std::string DefinitionName(NodeClass cls, uint32_t def) {
			if (def == kInvalid) return {};
			switch (cls) {
			case NodeClass::Value:
			case NodeClass::External:
			case NodeClass::Mix:
			case NodeClass::Weight:
			case NodeClass::Layer:
				return GetNodeDef(def).name;
			case NodeClass::Closure:
				return GetKindSchema(def).node;
			case NodeClass::Extension:
				return GetExtensionSchema(def).node;
			case NodeClass::Call:
			case NodeClass::Custom:
			case NodeClass::Parameter:
			case NodeClass::Fold:
				return {};
			}
			return {};
		}
		bool DefinitionByName(NodeClass cls) {
			return cls == NodeClass::Value || cls == NodeClass::External || cls == NodeClass::Mix || cls == NodeClass::Weight ||
				   cls == NodeClass::Layer || cls == NodeClass::Closure || cls == NodeClass::Extension;
		}
		uint32_t ResolveDefinition(NodeClass cls, const std::string& name) {
			uint32_t id = kInvalid;
			switch (cls) {
			case NodeClass::Closure:
				id = FindKindSchema(name);
				break;
			case NodeClass::Extension:
				id = FindExtensionSchema(name);
				break;
			default:
				id = FindNodeDef(name);
				break;
			}
			if (id == kInvalid) throw std::runtime_error(std::format("no definition '{}' ({}) in this process", name, NodeClassName(cls)));
			return id;
		}

		void WriteBody(Writer& w, const GraphBody& body) {
			w.U32(static_cast<uint32_t>(body.nodes.size()));
			for (const Node& n : body.nodes) {
				w.U8(static_cast<uint8_t>(n.cls));
				if (DefinitionByName(n.cls)) {
					w.U8(n.def == kInvalid ? 0u : 1u);
					w.Str(DefinitionName(n.cls, n.def));
				} else {
					w.U32(n.def);
				}
				w.Str(n.name);
				w.U32(n.firstInput);
				w.U32(n.inputCount);
				w.U32(n.firstOutput);
				w.U32(n.outputCount);
				w.U32(n.external);
				w.U8(static_cast<uint8_t>(n.colorSpace));
				w.U8(n.branch ? 1u : 0u);
			}
			w.U32(static_cast<uint32_t>(body.inputs.size()));
			for (const Input& in : body.inputs) {
				w.U8(static_cast<uint8_t>(in.source));
				w.U32(in.literal);
				WritePort(w, in.port);
			}
			w.U32(static_cast<uint32_t>(body.outputTypes.size()));
			for (const ValueType& t : body.outputTypes) WriteType(w, t);
		}
		GraphBody ReadBody(Reader& r) {
			GraphBody body;
			body.nodes.resize(r.Count());
			for (Node& n : body.nodes) {
				n.cls = static_cast<NodeClass>(r.U8());
				if (n.cls > NodeClass::Fold) throw std::runtime_error("a node class out of range");
				if (DefinitionByName(n.cls)) {
					const bool set = r.U8() != 0u;
					const std::string name = r.Str();
					n.def = set ? ResolveDefinition(n.cls, name) : kInvalid;
				} else {
					n.def = r.U32();
				}
				n.name = r.Str();
				n.firstInput = r.U32();
				n.inputCount = r.U32();
				n.firstOutput = r.U32();
				n.outputCount = r.U32();
				n.external = r.U32();
				n.colorSpace = static_cast<ColorSpace>(r.U8());
				n.branch = r.U8() != 0u;
			}
			body.inputs.resize(r.Count());
			for (Input& in : body.inputs) {
				in.source = static_cast<InputSource>(r.U8());
				in.literal = r.U32();
				in.port = ReadPort(r);
			}
			body.outputTypes.resize(r.Count());
			for (ValueType& t : body.outputTypes) t = ReadType(r);
			return body;
		}

		void WriteParameter(Writer& w, const FunctionParameter& p) {
			w.Str(p.name);
			WriteType(w, p.type);
			WriteValue(w, p.defaultValue);
			w.U8(p.uniform ? 1u : 0u);
			w.Str(p.defaultGeomprop);
		}
		FunctionParameter ReadParameter(Reader& r) {
			FunctionParameter p;
			p.name = r.Str();
			p.type = ReadType(r);
			p.defaultValue = ReadValue(r);
			p.uniform = r.U8() != 0u;
			p.defaultGeomprop = r.Str();
			return p;
		}
		void WriteOutput(Writer& w, const FunctionOutput& o) {
			w.Str(o.name);
			WriteType(w, o.type);
			WritePort(w, o.port);
		}
		FunctionOutput ReadOutput(Reader& r) {
			FunctionOutput o;
			o.name = r.Str();
			o.type = ReadType(r);
			o.port = ReadPort(r);
			return o;
		}
	} // namespace

	std::string SerializeMaterialGraph(const MaterialGraph& g) {
		Writer w;
		w.U32(kMagic);
		w.U32(kMaterialGraphSerialVersion);
		w.Str(g.name);
		WriteBody(w, g.body);
		w.U32(static_cast<uint32_t>(g.literals.size()));
		for (const Value& v : g.literals) WriteValue(w, v);
		w.U32(static_cast<uint32_t>(g.staticLiterals.size()));
		for (const uint32_t l : g.staticLiterals) w.U32(l);
		w.U32(static_cast<uint32_t>(g.externals.size()));
		for (const ExternalDecl& e : g.externals) {
			w.Str(e.name);
			WriteType(w, e.type);
			w.U8(static_cast<uint8_t>(e.colorSpace));
			w.U8(static_cast<uint8_t>(e.missing));
			w.U8(static_cast<uint8_t>(e.origin));
			w.U8(static_cast<uint8_t>(e.read));
			w.Str(e.field);
			w.U32(e.function);
			w.U32(e.node);
			WriteValue(w, e.fallback);
		}
		w.U32(static_cast<uint32_t>(g.functions.size()));
		for (const GraphFunction& f : g.functions) {
			w.Str(f.name);
			w.Str(f.node);
			w.U32(f.version);
			w.U32(static_cast<uint32_t>(f.parameters.size()));
			for (const FunctionParameter& p : f.parameters) WriteParameter(w, p);
			w.U32(static_cast<uint32_t>(f.outputs.size()));
			for (const FunctionOutput& o : f.outputs) WriteOutput(w, o);
			WriteBody(w, f.body);
		}
		w.U32(static_cast<uint32_t>(g.customDefs.size()));
		for (const CustomNodeDef& c : g.customDefs) {
			w.Str(c.name);
			w.Str(c.node);
			w.U32(c.version);
			w.U32(static_cast<uint32_t>(c.inputs.size()));
			for (const FunctionParameter& p : c.inputs) WriteParameter(w, p);
			w.U32(static_cast<uint32_t>(c.outputs.size()));
			for (const FunctionOutput& o : c.outputs) WriteOutput(w, o);
			w.Str(c.hlslFile);
			w.Str(c.hlslFunction);
			w.U8(c.pure ? 1u : 0u);
			w.U8(static_cast<uint8_t>(c.derivative));
			w.Str(c.derivativeInput);
			w.U32(static_cast<uint32_t>(c.requirements.size()));
			for (const std::string& req : c.requirements) w.Str(req);
			w.U32(c.stages);
			w.U32(static_cast<uint32_t>(c.surface.closures.size()));
			for (const DeclaredClosure& d : c.surface.closures) {
				w.U32(static_cast<uint32_t>(d.kind));
				w.U8(d.glint ? 1u : 0u);
			}
		}
		const MaterialOutputs& o = g.outputs;
		WritePort(w, o.surface);
		WritePort(w, o.coverage);
		w.U8(static_cast<uint8_t>(o.alphaMode));
		WritePort(w, o.alphaCutoff);
		w.U8(o.twoSided ? 1u : 0u);
		WritePort(w, o.displacement);
		WritePort(w, o.occlusion);
		w.U32(static_cast<uint32_t>(o.blend.size()));
		for (const BlendExport& b : o.blend) {
			w.Str(b.name);
			WritePort(w, b.port);
		}
		return std::move(w.bytes);
	}

	std::optional<MaterialGraph> DeserializeMaterialGraph(std::string_view bytes, std::string& error) {
		try {
			Reader r(bytes);
			if (r.U32() != kMagic) throw std::runtime_error("not a material graph");
			if (const uint32_t version = r.U32(); version != kMaterialGraphSerialVersion)
				throw std::runtime_error(std::format("graph format version {} (this build reads {})", version, kMaterialGraphSerialVersion));
			MaterialGraph g;
			g.name = r.Str();
			g.body = ReadBody(r);
			g.literals.resize(r.Count());
			for (Value& v : g.literals) v = ReadValue(r);
			g.staticLiterals.resize(r.Count());
			for (uint32_t& l : g.staticLiterals) l = r.U32();
			g.externals.resize(r.Count());
			for (ExternalDecl& e : g.externals) {
				e.name = r.Str();
				e.type = ReadType(r);
				e.colorSpace = static_cast<ColorSpace>(r.U8());
				e.missing = static_cast<MissingPolicy>(r.U8());
				e.origin = static_cast<ExternalOrigin>(r.U8());
				e.read = static_cast<ExternalRead>(r.U8());
				e.field = r.Str();
				e.function = r.U32();
				e.node = r.U32();
				e.fallback = ReadValue(r);
			}
			g.functions.resize(r.Count());
			for (GraphFunction& f : g.functions) {
				f.name = r.Str();
				f.node = r.Str();
				f.version = r.U32();
				f.parameters.resize(r.Count());
				for (FunctionParameter& p : f.parameters) p = ReadParameter(r);
				f.outputs.resize(r.Count());
				for (FunctionOutput& o : f.outputs) o = ReadOutput(r);
				f.body = ReadBody(r);
			}
			g.customDefs.resize(r.Count());
			for (CustomNodeDef& c : g.customDefs) {
				c.name = r.Str();
				c.node = r.Str();
				c.version = r.U32();
				c.inputs.resize(r.Count());
				for (FunctionParameter& p : c.inputs) p = ReadParameter(r);
				c.outputs.resize(r.Count());
				for (FunctionOutput& o : c.outputs) o = ReadOutput(r);
				c.hlslFile = r.Str();
				c.hlslFunction = r.Str();
				c.pure = r.U8() != 0u;
				c.derivative = static_cast<DerivativeRule>(r.U8());
				c.derivativeInput = r.Str();
				c.requirements.resize(r.Count());
				for (std::string& req : c.requirements) req = r.Str();
				c.stages = r.U32();
				c.surface.closures.resize(r.Count());
				for (DeclaredClosure& d : c.surface.closures) {
					d.kind = static_cast<ClosureKind>(r.U32());
					d.glint = r.U8() != 0u;
				}
			}
			MaterialOutputs& o = g.outputs;
			o.surface = ReadPort(r);
			o.coverage = ReadPort(r);
			o.alphaMode = static_cast<AlphaMode>(r.U8());
			o.alphaCutoff = ReadPort(r);
			o.twoSided = r.U8() != 0u;
			o.displacement = ReadPort(r);
			o.occlusion = ReadPort(r);
			o.blend.resize(r.Count());
			for (BlendExport& b : o.blend) {
				b.name = r.Str();
				b.port = ReadPort(r);
			}
			if (!r.AtEnd()) throw std::runtime_error("bytes past the graph");
			return g;
		} catch (const std::exception& e) {
			error = e.what();
			return std::nullopt;
		}
	}

} // namespace slab::mg
