#include "Materials/ProviderLibrary.h"

#include <algorithm>
#include <charconv>
#include <fstream>
#include <optional>
#include <sstream>

namespace materials {

	namespace {
		using slab::mg::Diagnostic;
		using slab::mg::DiagnosticCode;
		using slab::mg::Severity;

		// --- A small XML reader: elements, attributes, comments, the declaration, CDATA and character data skipped ----------

		struct XmlElement {
			std::string name;
			std::vector<std::pair<std::string, std::string>> attributes;
			std::vector<XmlElement> children;
			uint32_t line = 0;
			const std::string* Attr(std::string_view key) const {
				for (const auto& [k, v] : attributes) {
					if (k == key) return &v;
				}
				return nullptr;
			}
			std::string Get(std::string_view key) const {
				const std::string* v = Attr(key);
				return v ? *v : std::string();
			}
		};

		class XmlReader {
		  public:
			explicit XmlReader(std::string_view text) : m_text(text) {}

			// The root element, or nullopt with `error` set.
			std::optional<XmlElement> Read(std::string& error) {
				try {
					SkipMisc();
					if (AtEnd() || Peek() != '<') Fail("no root element");
					XmlElement root = Element();
					SkipMisc();
					if (!AtEnd()) Fail("text after the root element");
					return root;
				} catch (const std::string& message) {
					error = "line " + std::to_string(m_line) + ": " + message;
					return std::nullopt;
				}
			}

		  private:
			bool AtEnd() const { return m_pos >= m_text.size(); }
			char Peek() const { return m_text[m_pos]; }
			bool Starts(std::string_view s) const { return m_text.substr(m_pos, s.size()) == s; }
			[[noreturn]] void Fail(const std::string& message) const { throw message; }
			void Advance(size_t n = 1) {
				for (size_t i = 0; i < n && m_pos < m_text.size(); ++i) {
					if (m_text[m_pos] == '\n') ++m_line;
					++m_pos;
				}
			}
			void SkipSpace() {
				while (!AtEnd() && (Peek() == ' ' || Peek() == '\t' || Peek() == '\r' || Peek() == '\n')) Advance();
			}
			void SkipUntil(std::string_view end, const char* what) {
				const size_t at = m_text.find(end, m_pos);
				if (at == std::string_view::npos) Fail(std::string("unterminated ") + what);
				Advance(at + end.size() - m_pos);
			}
			// Whitespace, comments, processing instructions and a doctype between elements.
			void SkipMisc() {
				for (;;) {
					SkipSpace();
					if (Starts("<!--")) SkipUntil("-->", "comment");
					else if (Starts("<?")) SkipUntil("?>", "processing instruction");
					else if (Starts("<!DOCTYPE")) SkipUntil(">", "doctype");
					else return;
				}
			}
			static bool NameChar(char c) {
				return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.' || c == ':';
			}
			std::string Name() {
				const size_t start = m_pos;
				while (!AtEnd() && NameChar(Peek())) Advance();
				if (m_pos == start) Fail("a name was expected");
				return std::string(m_text.substr(start, m_pos - start));
			}
			std::string Decode(std::string_view raw) const {
				std::string out;
				out.reserve(raw.size());
				for (size_t i = 0; i < raw.size(); ++i) {
					if (raw[i] != '&') {
						out += raw[i];
						continue;
					}
					const size_t semi = raw.find(';', i);
					if (semi == std::string_view::npos) Fail("an unterminated entity");
					const std::string_view entity = raw.substr(i + 1, semi - i - 1);
					if (entity == "lt") out += '<';
					else if (entity == "gt") out += '>';
					else if (entity == "amp") out += '&';
					else if (entity == "quot") out += '"';
					else if (entity == "apos") out += '\'';
					else if (!entity.empty() && entity[0] == '#') {
						uint32_t code = 0;
						const bool hex = entity.size() > 1 && (entity[1] == 'x' || entity[1] == 'X');
						const std::string_view digits = entity.substr(hex ? 2 : 1);
						const auto [end, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), code, hex ? 16 : 10);
						if (ec != std::errc() || end != digits.data() + digits.size() || code > 0x7f) Fail("an unsupported character reference");
						out += static_cast<char>(code);
					} else {
						Fail("an unknown entity &" + std::string(entity) + ";");
					}
					i = semi;
				}
				return out;
			}
			XmlElement Element() {
				XmlElement e;
				e.line = m_line;
				Advance(); // '<'
				e.name = Name();
				for (;;) {
					SkipSpace();
					if (AtEnd()) Fail("an unterminated tag <" + e.name + ">");
					if (Starts("/>")) {
						Advance(2);
						return e;
					}
					if (Peek() == '>') {
						Advance();
						break;
					}
					std::string key = Name();
					SkipSpace();
					if (AtEnd() || Peek() != '=') Fail("attribute " + key + " has no value");
					Advance();
					SkipSpace();
					if (AtEnd() || (Peek() != '"' && Peek() != '\'')) Fail("attribute " + key + " is not quoted");
					const char quote = Peek();
					Advance();
					const size_t end = m_text.find(quote, m_pos);
					if (end == std::string_view::npos) Fail("attribute " + key + " is unterminated");
					std::string value = Decode(m_text.substr(m_pos, end - m_pos));
					Advance(end + 1 - m_pos);
					if (e.Attr(key)) Fail("attribute " + key + " appears twice on <" + e.name + ">");
					e.attributes.emplace_back(std::move(key), std::move(value));
				}
				// Content: child elements; character data, comments and CDATA are skipped.
				for (;;) {
					if (AtEnd()) Fail("<" + e.name + "> is not closed");
					if (Starts("</")) {
						Advance(2);
						const std::string closing = Name();
						if (closing != e.name) Fail("</" + closing + "> closes <" + e.name + ">");
						SkipSpace();
						if (AtEnd() || Peek() != '>') Fail("an unterminated closing tag </" + closing + ">");
						Advance();
						return e;
					}
					if (Starts("<!--")) SkipUntil("-->", "comment");
					else if (Starts("<![CDATA[")) SkipUntil("]]>", "CDATA section");
					else if (Starts("<?")) SkipUntil("?>", "processing instruction");
					else if (Peek() == '<') e.children.push_back(Element());
					else Advance();
				}
			}

			std::string_view m_text;
			size_t m_pos = 0;
			uint32_t m_line = 1;
		};

		// --- The library ---------------------------------------------------------------------------------------------------

		std::vector<std::string> SplitList(std::string_view text) {
			std::vector<std::string> out;
			size_t start = 0;
			while (start <= text.size()) {
				size_t end = text.find(',', start);
				if (end == std::string_view::npos) end = text.size();
				std::string_view item = text.substr(start, end - start);
				while (!item.empty() && (item.front() == ' ' || item.front() == '\t')) item.remove_prefix(1);
				while (!item.empty() && (item.back() == ' ' || item.back() == '\t')) item.remove_suffix(1);
				if (!item.empty()) out.emplace_back(item);
				start = end + 1;
			}
			return out;
		}

		class LibraryParser {
		  public:
			LibraryParser(ProviderLibrary& out, std::string_view shaderRoot) : m_out(out), m_root(shaderRoot) {}

			void Run(const XmlElement& root) {
				if (root.name != "materialx") {
					Error(DiagnosticCode::LoadFailed, root.name, root.line, "the root element is <" + root.name + ">, not <materialx>");
					return;
				}
				std::map<std::string, const XmlElement*, std::less<>> nodedefs;
				for (const XmlElement& e : root.children) {
					if (e.name == "nodedef") {
						const std::string name = e.Get("name");
						if (name.empty()) Error(DiagnosticCode::ProviderInvalid, "nodedef", e.line, "a node definition without a name");
						else if (!nodedefs.emplace(name, &e).second) Error(DiagnosticCode::ProviderDuplicate, name, e.line, "node definition " + name + " appears twice");
					}
				}
				std::map<std::string, bool, std::less<>> implemented;
				for (const XmlElement& e : root.children) {
					if (e.name == "implementation") Implementation(e, nodedefs, implemented);
					else if (e.name == "br_external") External(e);
				}
				for (const auto& [name, element] : nodedefs) {
					if (!implemented.contains(name)) {
						Warning(name, element->line, "node definition " + name + " has no brhlsl implementation: it provides nothing");
					}
				}
			}

		  private:
			void Report(Severity severity, DiagnosticCode code, const std::string& name, uint32_t line, const std::string& message) {
				Diagnostic d;
				d.severity = severity;
				d.code = code;
				d.nodeName = name;
				d.message = (m_out.origin.empty() ? std::string() : m_out.origin + ":") + std::to_string(line) + ": " + message;
				m_out.diagnostics.push_back(std::move(d));
			}
			void Error(DiagnosticCode code, const std::string& name, uint32_t line, const std::string& message) {
				Report(Severity::Error, code, name, line, message);
			}
			void Warning(const std::string& name, uint32_t line, const std::string& message) {
				Report(Severity::Warning, DiagnosticCode::ProviderInvalid, name, line, message);
			}

			std::optional<bool> Flag(const XmlElement& e, std::string_view key, bool fallback, const std::string& name) {
				const std::string* v = e.Attr(key);
				if (!v) return fallback;
				if (*v == "true") return true;
				if (*v == "false") return false;
				Error(DiagnosticCode::ProviderInvalid, name, e.line, std::string(key) + " is '" + *v + "', not true or false");
				return std::nullopt;
			}

			// The contract's terms shared by both forms. False when a term does not parse (each reported).
			bool Terms(const XmlElement& e, const std::string& name, slab::mg::ProviderRegistration& p) {
				bool ok = true;
				for (const std::string& r : SplitList(e.Get("brrequires"))) {
					if (const std::optional<uint32_t> bit = slab::mg::ParseRequirement(r)) {
						p.requirements.bits |= *bit;
					} else {
						Error(DiagnosticCode::ProviderInvalid, name, e.line, "unknown requirement '" + r + "'");
						ok = false;
					}
				}
				if (const std::string* stages = e.Attr("brstages")) {
					if (const std::optional<uint32_t> parsed = slab::mg::ParseStages(*stages)) {
						p.stages = *parsed;
					} else {
						Error(DiagnosticCode::ProviderInvalid, name, e.line, "unknown brstages '" + *stages + "'");
						ok = false;
					}
				}
				if (const std::string* domain = e.Attr("brdomain")) {
					if (*domain == "surface") p.domain = slab::mg::ProviderDomain::Surface;
					else if (*domain == "field") p.domain = slab::mg::ProviderDomain::Field;
					else if (*domain == "screen") p.domain = slab::mg::ProviderDomain::Screen;
					else {
						Error(DiagnosticCode::ProviderInvalid, name, e.line, "unknown brdomain '" + *domain + "' (surface, field or screen)");
						ok = false;
					}
				}
				if (const std::string* version = e.Attr("brversion")) {
					uint32_t v = 0;
					const auto [end, ec] = std::from_chars(version->data(), version->data() + version->size(), v);
					if (ec != std::errc() || end != version->data() + version->size() || v == 0) {
						Error(DiagnosticCode::ProviderInvalid, name, e.line, "brversion '" + *version + "' is not a positive integer");
						ok = false;
					} else {
						p.version = v;
					}
				}
				const auto flag = [&](std::string_view key, bool fallback, bool& out) {
					if (const std::optional<bool> v = Flag(e, key, fallback, name)) out = *v;
					else ok = false;
				};
				flag("brdeterministic", true, p.deterministic);
				flag("brtimedependent", false, p.timeDependent);
				flag("brfootprint", false, p.footprintFiltered);
				flag("brgradient", false, p.providesGradient);
				flag("brprevious", false, p.previousFrame);
				if (const std::string* slot = e.Attr("brslot")) {
					if (*slot == "perframe") p.slotClass = slab::mg::SlotClass::PerFrameDynamic;
					else if (*slot == "perinstance") p.slotClass = slab::mg::SlotClass::PerInstance;
					else if (*slot != "none") {
						Error(DiagnosticCode::ProviderInvalid, name, e.line, "unknown brslot '" + *slot + "' (perframe, perinstance or none)");
						ok = false;
					}
				}
				p.resources = SplitList(e.Get("brresources"));
				std::sort(p.resources.begin(), p.resources.end());
				p.resources.erase(std::unique(p.resources.begin(), p.resources.end()), p.resources.end());
				return ok;
			}

			std::string File(const std::string& file) const {
				if (file.empty()) return file;
				return m_root.empty() ? file : m_root + file;
			}

			std::optional<slab::mg::BaseType> Type(const XmlElement& e, const std::string& name, std::string_view what) {
				const std::string type = e.Get("type");
				const slab::mg::BaseType base = slab::mg::ParseType(type);
				if (base == slab::mg::BaseType::Invalid) {
					Error(DiagnosticCode::ProviderInvalid, name, e.line, std::string(what) + " has unknown type '" + type + "'");
					return std::nullopt;
				}
				return base;
			}

			void Implementation(const XmlElement& impl, const std::map<std::string, const XmlElement*, std::less<>>& nodedefs,
				std::map<std::string, bool, std::less<>>& implemented) {
				if (impl.Get("target") != "brhlsl") return; // another target's implementation: not ours
				const std::string nodedefName = impl.Get("nodedef");
				const auto found = nodedefs.find(nodedefName);
				if (found == nodedefs.end()) {
					Error(DiagnosticCode::ProviderInvalid, impl.Get("name"), impl.line,
						"implementation " + impl.Get("name") + " names node definition '" + nodedefName + "', which the library does not define");
					return;
				}
				if (implemented.contains(nodedefName)) {
					Error(DiagnosticCode::ProviderDuplicate, nodedefName, impl.line, "node definition " + nodedefName + " has two brhlsl implementations");
					return;
				}
				implemented[nodedefName] = true;
				const XmlElement& def = *found->second;
				slab::mg::ProviderRegistration p;
				p.name = nodedefName;
				p.shape = slab::mg::ProviderShape::Function;
				p.hlslFile = File(impl.Get("file"));
				p.hlslFunction = impl.Get("function");
				bool ok = true;
				if (impl.Get("file").empty() || p.hlslFunction.empty()) {
					Error(DiagnosticCode::ProviderInvalid, nodedefName, impl.line, "implementation of " + nodedefName + " needs a file and a function");
					ok = false;
				}
				ok = Terms(impl, nodedefName, p) && ok;

				slab::mg::CustomNodeDef node;
				node.name = nodedefName;
				node.node = def.Get("node");
				node.version = p.version;
				node.requirements = SplitList(impl.Get("brrequires"));
				node.stages = p.stages;
				if (const std::optional<bool> pure = Flag(impl, "brpure", false, nodedefName)) node.pure = *pure;
				else ok = false;
				const std::string derivative = impl.Get("brderivative");
				if (derivative == "none") {
					node.derivative = slab::mg::DerivativeRule::None;
				} else if (derivative.rfind("passthrough", 0) == 0) {
					node.derivative = slab::mg::DerivativeRule::Passthrough;
					const size_t colon = derivative.find(':');
					node.derivativeInput = colon == std::string::npos ? std::string() : derivative.substr(colon + 1);
				} else if (derivative == "provided") {
					node.derivative = slab::mg::DerivativeRule::Provided;
				} else if (derivative == "finite") {
					node.derivative = slab::mg::DerivativeRule::Finite;
				} else if (!derivative.empty()) {
					Error(DiagnosticCode::ProviderInvalid, nodedefName, impl.line, "unknown brderivative '" + derivative + "'");
					ok = false;
				}
				for (const XmlElement& child : def.children) {
					if (child.name == "input") {
						slab::mg::FunctionParameter in;
						in.name = child.Get("name");
						const std::optional<slab::mg::BaseType> type = Type(child, nodedefName, "input " + in.name);
						if (!type) {
							ok = false;
							continue;
						}
						in.type = { *type, slab::mg::Space::None };
						in.uniform = child.Get("uniform") == "true";
						in.defaultGeomprop = child.Get("defaultgeomprop");
						in.defaultValue = slab::mg::Value::Of(*type);
						if (const std::string* value = child.Attr("value")) {
							if (const std::optional<slab::mg::Value> parsed = slab::mg::ParseValue(*type, *value)) {
								in.defaultValue = *parsed;
							} else {
								Error(DiagnosticCode::ProviderInvalid, nodedefName, child.line, "input " + in.name + " has value '" + *value + "', not a " + child.Get("type"));
								ok = false;
							}
						}
						node.inputs.push_back(std::move(in));
					} else if (child.name == "output") {
						slab::mg::FunctionOutput out;
						out.name = child.Get("name");
						const std::optional<slab::mg::BaseType> type = Type(child, nodedefName, "output " + out.name);
						if (!type) {
							ok = false;
							continue;
						}
						out.type = { *type, slab::mg::Space::None };
						node.outputs.push_back(std::move(out));
					}
				}
				if (node.outputs.empty()) {
					Error(DiagnosticCode::ProviderInvalid, nodedefName, def.line, "node definition " + nodedefName + " has no output");
					ok = false;
				} else {
					p.type = node.outputs.front().type;
				}
				const std::string shape = def.Attr("brshape") ? def.Get("brshape") : impl.Get("brshape");
				if (!shape.empty()) {
					if (const std::optional<slab::mg::CustomSurfaceShape> parsed = slab::mg::ParseSurfaceShape(shape)) {
						node.surface = *parsed;
					} else {
						Error(DiagnosticCode::ProviderInvalid, nodedefName, def.line, "unknown brshape '" + shape + "'");
						ok = false;
					}
				} else if (node.IsSurface()) {
					Error(DiagnosticCode::ProviderInvalid, nodedefName, def.line, "surface node " + nodedefName + " declares no brshape");
					ok = false;
				}
				if (!ok) return;
				m_out.providers.push_back(std::move(p));
				m_out.nodes.push_back(std::move(node));
			}

			void External(const XmlElement& e) {
				std::string name;
				for (const XmlElement& child : e.children) {
					if (child.name == "input" && child.Get("name") == "name") name = child.Get("value");
				}
				if (name.empty()) {
					Error(DiagnosticCode::ProviderInvalid, e.Get("name"), e.line, "br_external " + e.Get("name") + " has no name input");
					return;
				}
				slab::mg::ProviderRegistration p;
				p.name = name;
				bool ok = true;
				// A record list (brrecord, OP9.2) is counted: its type is integer, and may be left out.
				const std::string* record = e.Attr("brrecord");
				const std::optional<slab::mg::BaseType> type =
					record && !e.Attr("type") ? std::optional<slab::mg::BaseType>(slab::mg::BaseType::Integer) : Type(e, name, "br_external " + name);
				if (type) p.type = { *type, slab::mg::Space::None };
				else ok = false;
				const std::string shape = e.Get("brshape");
				if (shape.empty() || shape == "host") p.shape = slab::mg::ProviderShape::Host;
				else if (shape == "function") p.shape = slab::mg::ProviderShape::Function;
				else if (shape == "view") p.shape = slab::mg::ProviderShape::ResourceView;
				else if (shape == "stream") p.shape = slab::mg::ProviderShape::GeometryStream;
				else {
					Error(DiagnosticCode::ProviderInvalid, name, e.line, "unknown brshape '" + shape + "' (host, function, view or stream)");
					ok = false;
				}
				if (const std::string* space = e.Attr("brspace")) {
					if (const std::optional<slab::mg::Space> parsed = slab::mg::ParseSpace(*space)) {
						p.type.space = *parsed;
					} else {
						Error(DiagnosticCode::ProviderInvalid, name, e.line, "unknown brspace '" + *space + "'");
						ok = false;
					}
				}
				if (const std::string* colorspace = e.Attr("colorspace")) {
					if (const std::optional<slab::mg::ColorSpace> parsed = slab::mg::ParseColorSpace(*colorspace)) {
						p.colorSpace = *parsed;
					} else {
						Error(DiagnosticCode::ProviderInvalid, name, e.line, "unknown colorspace '" + *colorspace + "'");
						ok = false;
					}
				}
				ok = Terms(e, name, p) && ok;
				p.fallbackResource = e.Get("brfallback");
				p.exportName = e.Get("brexport");
				p.encoding = e.Get("brencoding");
				p.addressing = e.Get("braddressing");
				p.stateResource = e.Get("brstate");
				if (p.shape == slab::mg::ProviderShape::ResourceView) {
					// A view with a generated accessor (OP8.3) reads its coordinate from the host: world-planar the position, uv
					// UV set 0. Screen and instance addressings parse; generation reports them (no accessor yet).
					const slab::mg::ViewAddressing addressing = slab::mg::ParseViewAddressing(p.addressing);
					if (!p.addressing.empty() && addressing == slab::mg::ViewAddressing::Invalid) {
						Error(DiagnosticCode::ProviderInvalid, name, e.line,
							"unknown braddressing '" + p.addressing + "' (world-planar, uv, screen or instance)");
						ok = false;
					}
					if (addressing == slab::mg::ViewAddressing::WorldPlanar) p.requirements.bits |= slab::mg::kRequirePosition;
					if (addressing == slab::mg::ViewAddressing::Uv) p.requirements.bits |= slab::mg::kRequireTexcoord;
				}
				if (record) {
					// A record list: a view whose export holds records of this schema ("name:type, ..."; MaterialProviders.h
					// ParseRecordSchema). ProviderRegistry::Register checks the rest (a view with an export and a state).
					if (const std::optional<std::vector<slab::mg::RecordField>> fields = slab::mg::ParseRecordSchema(*record)) {
						p.record = *fields;
					} else {
						Error(DiagnosticCode::ProviderInvalid, name, e.line,
							"brrecord '" + *record + "' does not parse (\"field:type, ...\" with distinct names and record types)");
						ok = false;
					}
					if (p.shape != slab::mg::ProviderShape::ResourceView) {
						Error(DiagnosticCode::ProviderInvalid, name, e.line, "a brrecord list is a view (brshape=\"view\")");
						ok = false;
					}
				}
				if (p.shape == slab::mg::ProviderShape::Function) {
					p.hlslFile = File(e.Get("brfile"));
					p.hlslFunction = e.Get("brfunction");
				}
				if (p.shape == slab::mg::ProviderShape::GeometryStream) p.requirements.AddStream(name);
				if (ok) m_out.providers.push_back(std::move(p));
			}

			ProviderLibrary& m_out;
			std::string m_root;
		};
	} // namespace

	const slab::mg::CustomNodeDef* ProviderLibrary::FindNode(std::string_view name) const {
		for (const slab::mg::CustomNodeDef& node : nodes) {
			if (node.name == name) return &node;
		}
		return nullptr;
	}

	ProviderLibrary ParseProviderLibrary(std::string_view text, std::string_view shaderRoot, std::string_view origin) {
		ProviderLibrary out;
		out.origin = std::string(origin);
		std::string error;
		XmlReader reader(text);
		const std::optional<XmlElement> root = reader.Read(error);
		if (!root) {
			Diagnostic d;
			d.severity = Severity::Error;
			d.code = DiagnosticCode::LoadFailed;
			d.message = (out.origin.empty() ? std::string() : out.origin + ": ") + error;
			out.diagnostics.push_back(std::move(d));
			return out;
		}
		LibraryParser(out, shaderRoot).Run(*root);
		if (out.HasErrors()) {
			out.providers.clear();
			out.nodes.clear();
		}
		return out;
	}

	ProviderLibrary LoadProviderLibrary(const std::filesystem::path& path, std::string_view shaderRoot) {
		std::ifstream file(path, std::ios::binary);
		if (!file) {
			ProviderLibrary out;
			out.origin = path.generic_string();
			Diagnostic d;
			d.severity = Severity::Error;
			d.code = DiagnosticCode::LoadFailed;
			d.message = out.origin + ": the provider library does not read";
			out.diagnostics.push_back(std::move(d));
			return out;
		}
		std::ostringstream bytes;
		bytes << file.rdbuf();
		return ParseProviderLibrary(bytes.str(), shaderRoot, path.generic_string());
	}

	// --- ProviderSet -----------------------------------------------------------------------------------------------------

	ProviderSet::ProviderSet() : m_registry(std::make_shared<const slab::mg::ProviderRegistry>()) {}

	std::shared_ptr<const slab::mg::ProviderRegistry> ProviderSet::Snapshot() const {
		std::scoped_lock lock(m_mutex);
		return m_registry;
	}

	uint64_t ProviderSet::Revision() const {
		std::scoped_lock lock(m_mutex);
		return m_revision;
	}

	ProviderSet::Registered ProviderSet::Register(slab::mg::ProviderRegistration registration) {
		std::vector<slab::mg::ProviderRegistration> one;
		one.push_back(std::move(registration));
		return Add(std::move(one), {});
	}

	ProviderSet::Registered ProviderSet::Register(const ProviderLibrary& library) {
		return Add(library.HasErrors() ? std::vector<slab::mg::ProviderRegistration>{} : library.providers, library.diagnostics);
	}

	ProviderSet::Registered ProviderSet::Register(const slab::mg::ProviderRegistry& registry) {
		std::vector<slab::mg::ProviderRegistration> all;
		for (const std::string& name : registry.Names()) {
			if (const auto found = registry.Find(name)) all.push_back(*found);
		}
		return Add(std::move(all), {});
	}

	ProviderSet::Registered ProviderSet::Add(std::vector<slab::mg::ProviderRegistration> registrations, std::vector<slab::mg::Diagnostic> diagnostics) {
		Registered result;
		result.diagnostics = std::move(diagnostics);
		std::vector<std::shared_ptr<const Listener>> listeners;
		{
			std::scoped_lock lock(m_mutex);
			if (!slab::mg::HasErrors(result.diagnostics)) {
				slab::mg::ProviderRegistry next = *m_registry;
				std::vector<std::string> names;
				for (slab::mg::ProviderRegistration& r : registrations) {
					std::string name = r.name;
					const std::vector<slab::mg::Diagnostic> d = next.Register(std::move(r));
					result.diagnostics.insert(result.diagnostics.end(), d.begin(), d.end());
					if (!slab::mg::HasErrors(d)) names.push_back(std::move(name));
				}
				if (!slab::mg::HasErrors(result.diagnostics) && !names.empty()) {
					m_registry = std::make_shared<const slab::mg::ProviderRegistry>(std::move(next));
					++m_revision;
					result.names = std::move(names);
					for (const auto& [id, listener] : m_listeners) listeners.push_back(listener);
				}
			}
		}
		for (const auto& listener : listeners) (*listener)(result.names);
		return result;
	}

	uint64_t ProviderSet::Listen(Listener listener) {
		std::scoped_lock lock(m_mutex);
		const uint64_t id = m_nextListener++;
		m_listeners.emplace(id, std::make_shared<const Listener>(std::move(listener)));
		return id;
	}

	void ProviderSet::Unlisten(uint64_t id) {
		std::scoped_lock lock(m_mutex);
		m_listeners.erase(id);
	}

	ProviderSet& Providers() {
		static ProviderSet set;
		return set;
	}

	ProviderSet::Registered RegisterProviderLibrary(const std::filesystem::path& path, std::string_view shaderRoot) {
		return Providers().Register(LoadProviderLibrary(path, shaderRoot));
	}

	// --- ProviderDependents ------------------------------------------------------------------------------------------------

	void ProviderDependents::Note(uint64_t key, std::vector<std::string> unboundNames) {
		std::scoped_lock lock(m_mutex);
		if (unboundNames.empty()) m_unbound.erase(key);
		else m_unbound[key] = std::move(unboundNames);
	}

	void ProviderDependents::Forget(uint64_t key) {
		std::scoped_lock lock(m_mutex);
		m_unbound.erase(key);
	}

	std::vector<uint64_t> ProviderDependents::TakeInvalidated(std::span<const std::string> registered) {
		std::vector<uint64_t> out;
		std::scoped_lock lock(m_mutex);
		for (auto it = m_unbound.begin(); it != m_unbound.end();) {
			const bool hit = std::any_of(it->second.begin(), it->second.end(), [&](const std::string& unbound) {
				return std::any_of(registered.begin(), registered.end(),
					[&](const std::string& name) { return slab::mg::ProviderNameMatches(name, unbound); });
			});
			if (hit) {
				out.push_back(it->first);
				it = m_unbound.erase(it);
			} else {
				++it;
			}
		}
		return out;
	}

	size_t ProviderDependents::Size() const {
		std::scoped_lock lock(m_mutex);
		return m_unbound.size();
	}

} // namespace materials
