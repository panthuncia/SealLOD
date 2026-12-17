#include "Materials/ProviderLibrary.h"

#include <algorithm>
#include <charconv>
#include <cstring>
#include <fstream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace materials {

	// --- A library's document as elements -----------------------------------------------------------------------------------

	const std::string* LibraryElement::Attr(std::string_view key) const {
		for (const auto& [k, v] : attributes) {
			if (k == key) return &v;
		}
		return nullptr;
	}

	std::string LibraryElement::Get(std::string_view key) const {
		const std::string* v = Attr(key);
		return v ? *v : std::string();
	}

	uint64_t LibrarySourceHash(std::string_view text) {
		uint64_t h = 1469598103934665603ull; // FNV-1a, carriage returns skipped (a checkout's line endings do not matter)
		for (const char c : text) {
			if (c == '\r') continue;
			h = (h ^ static_cast<uint8_t>(c)) * 1099511628211ull;
		}
		return h;
	}

	std::filesystem::path SerializedLibraryPath(const std::filesystem::path& library) {
		std::filesystem::path out = library;
		out += std::string(kSerializedLibrarySuffix);
		return out;
	}

	namespace {
		using slab::mg::Diagnostic;
		using slab::mg::DiagnosticCode;
		using slab::mg::Severity;

		constexpr char kSerialMagic[4] = { 'B', 'R', 'P', 'L' };

		void PutU32(std::string& out, uint32_t v) {
			for (int i = 0; i < 4; ++i) out += static_cast<char>((v >> (8 * i)) & 0xffu);
		}
		void PutU64(std::string& out, uint64_t v) {
			for (int i = 0; i < 8; ++i) out += static_cast<char>((v >> (8 * i)) & 0xffu);
		}
		void PutString(std::string& out, std::string_view s) {
			PutU32(out, static_cast<uint32_t>(s.size()));
			out += s;
		}
		void PutElement(std::string& out, const LibraryElement& e) {
			PutString(out, e.name);
			PutU32(out, static_cast<uint32_t>(e.attributes.size()));
			for (const auto& [k, v] : e.attributes) {
				PutString(out, k);
				PutString(out, v);
			}
			PutU32(out, static_cast<uint32_t>(e.children.size()));
			for (const LibraryElement& child : e.children) PutElement(out, child);
		}

		class SerialReader {
		  public:
			explicit SerialReader(std::string_view bytes) : m_bytes(bytes) {}
			uint64_t Raw(int size) {
				if (m_bytes.size() - m_pos < static_cast<size_t>(size)) throw std::runtime_error("truncated");
				uint64_t v = 0;
				for (int i = 0; i < size; ++i) v |= static_cast<uint64_t>(static_cast<uint8_t>(m_bytes[m_pos + i])) << (8 * i);
				m_pos += static_cast<size_t>(size);
				return v;
			}
			uint32_t U32() { return static_cast<uint32_t>(Raw(4)); }
			uint64_t U64() { return Raw(8); }
			std::string String() {
				const uint32_t n = U32();
				if (m_bytes.size() - m_pos < n) throw std::runtime_error("truncated");
				std::string s(m_bytes.substr(m_pos, n));
				m_pos += n;
				return s;
			}
			LibraryElement Element(int depth) {
				if (depth > 64) throw std::runtime_error("nested too deep");
				LibraryElement e;
				e.name = String();
				const uint32_t attributes = U32();
				for (uint32_t i = 0; i < attributes; ++i) {
					std::string k = String();
					std::string v = String();
					e.attributes.emplace_back(std::move(k), std::move(v));
				}
				const uint32_t children = U32();
				for (uint32_t i = 0; i < children; ++i) e.children.push_back(Element(depth + 1));
				return e;
			}
			bool AtEnd() const { return m_pos == m_bytes.size(); }

		  private:
			std::string_view m_bytes;
			size_t m_pos = 0;
		};

		LibraryDocumentReader& DocumentReader() {
			static LibraryDocumentReader reader;
			return reader;
		}
		std::mutex& DocumentReaderMutex() {
			static std::mutex mutex;
			return mutex;
		}
	} // namespace

	std::string SerializeLibraryDocument(const LibraryElement& root, uint64_t sourceHash) {
		std::string out(kSerialMagic, sizeof(kSerialMagic));
		PutU32(out, kSerializedLibraryVersion);
		PutU64(out, sourceHash);
		PutElement(out, root);
		return out;
	}

	std::optional<SerializedLibraryDocument> DeserializeLibraryDocument(std::string_view bytes, std::string& error) {
		if (bytes.size() < 16 || std::memcmp(bytes.data(), kSerialMagic, sizeof(kSerialMagic)) != 0) {
			error = "not a serialized provider library";
			return std::nullopt;
		}
		try {
			SerialReader r(bytes.substr(sizeof(kSerialMagic)));
			const uint32_t version = r.U32();
			if (version != kSerializedLibraryVersion) {
				error = "serialized library version " + std::to_string(version) + ", this build reads " + std::to_string(kSerializedLibraryVersion);
				return std::nullopt;
			}
			SerializedLibraryDocument out;
			out.sourceHash = r.U64();
			out.root = r.Element(0);
			if (!r.AtEnd()) throw std::runtime_error("bytes after the document");
			return out;
		} catch (const std::exception& e) {
			error = std::string("the serialized library does not read (") + e.what() + ")";
			return std::nullopt;
		}
	}

	void SetLibraryDocumentReader(LibraryDocumentReader reader) {
		std::scoped_lock lock(DocumentReaderMutex());
		DocumentReader() = std::move(reader);
	}

	bool HasLibraryDocumentReader() {
		std::scoped_lock lock(DocumentReaderMutex());
		return static_cast<bool>(DocumentReader());
	}

	namespace {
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

			void Run(const LibraryElement& root) {
				if (root.name != "materialx") {
					Error(DiagnosticCode::LoadFailed, root.name, "the root element is <" + root.name + ">, not <materialx>");
					return;
				}
				std::map<std::string, const LibraryElement*, std::less<>> nodedefs;
				for (const LibraryElement& e : root.children) {
					if (e.name == "nodedef") {
						const Element at(*this, PathOf(e));
						const std::string name = e.Get("name");
						if (name.empty()) Error(DiagnosticCode::ProviderInvalid, "nodedef", "a node definition without a name");
						else if (!nodedefs.emplace(name, &e).second) Error(DiagnosticCode::ProviderDuplicate, name, "node definition " + name + " appears twice");
					}
				}
				std::map<std::string, bool, std::less<>> implemented;
				for (const LibraryElement& e : root.children) {
					if (e.name == "implementation") Implementation(e, nodedefs, implemented);
					else if (e.name == "br_external") External(e);
				}
				for (const auto& [name, element] : nodedefs) {
					if (!implemented.contains(name)) {
						const Element at(*this, PathOf(*element));
						Warning(name, "node definition " + name + " has no brhlsl implementation: it provides nothing");
					}
				}
			}

		  private:
			// The element being read, as a path in the document ("nodedef ND_x/input p"): diagnostics name it, since an element tree
			// has no line numbers (W152).
			static std::string PathOf(const LibraryElement& e) {
				const std::string name = e.Get("name");
				return name.empty() ? e.name : e.name + " " + name;
			}
			struct Element {
				LibraryParser& parser;
				std::string outer;
				Element(LibraryParser& p, std::string path) : parser(p), outer(std::exchange(p.m_path, std::move(path))) {}
				~Element() { parser.m_path = std::move(outer); }
				Element(const Element&) = delete;
				Element& operator=(const Element&) = delete;
			};

			void Report(Severity severity, DiagnosticCode code, const std::string& name, const std::string& message) {
				Diagnostic d;
				d.severity = severity;
				d.code = code;
				d.nodeName = name;
				d.message = (m_out.origin.empty() ? std::string() : m_out.origin + ": ") + (m_path.empty() ? std::string() : m_path + ": ") + message;
				m_out.diagnostics.push_back(std::move(d));
			}
			void Error(DiagnosticCode code, const std::string& name, const std::string& message) {
				Report(Severity::Error, code, name, message);
			}
			void Warning(const std::string& name, const std::string& message) {
				Report(Severity::Warning, DiagnosticCode::ProviderInvalid, name, message);
			}

			std::optional<bool> Flag(const LibraryElement& e, std::string_view key, bool fallback, const std::string& name) {
				const std::string* v = e.Attr(key);
				if (!v) return fallback;
				if (*v == "true") return true;
				if (*v == "false") return false;
				Error(DiagnosticCode::ProviderInvalid, name, std::string(key) + " is '" + *v + "', not true or false");
				return std::nullopt;
			}

			// The contract's terms shared by both forms. False when a term does not parse (each reported).
			bool Terms(const LibraryElement& e, const std::string& name, slab::mg::ProviderRegistration& p) {
				bool ok = true;
				for (const std::string& r : SplitList(e.Get("brrequires"))) {
					if (const std::optional<uint32_t> bit = slab::mg::ParseRequirement(r)) {
						p.requirements.bits |= *bit;
					} else {
						Error(DiagnosticCode::ProviderInvalid, name, "unknown requirement '" + r + "'");
						ok = false;
					}
				}
				if (const std::string* stages = e.Attr("brstages")) {
					if (const std::optional<uint32_t> parsed = slab::mg::ParseStages(*stages)) {
						p.stages = *parsed;
					} else {
						Error(DiagnosticCode::ProviderInvalid, name, "unknown brstages '" + *stages + "'");
						ok = false;
					}
				}
				if (const std::string* domain = e.Attr("brdomain")) {
					if (*domain == "surface") p.domain = slab::mg::ProviderDomain::Surface;
					else if (*domain == "field") p.domain = slab::mg::ProviderDomain::Field;
					else if (*domain == "screen") p.domain = slab::mg::ProviderDomain::Screen;
					else {
						Error(DiagnosticCode::ProviderInvalid, name, "unknown brdomain '" + *domain + "' (surface, field or screen)");
						ok = false;
					}
				}
				if (const std::string* version = e.Attr("brversion")) {
					uint32_t v = 0;
					const auto [end, ec] = std::from_chars(version->data(), version->data() + version->size(), v);
					if (ec != std::errc() || end != version->data() + version->size() || v == 0) {
						Error(DiagnosticCode::ProviderInvalid, name, "brversion '" + *version + "' is not a positive integer");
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
						Error(DiagnosticCode::ProviderInvalid, name, "unknown brslot '" + *slot + "' (perframe, perinstance or none)");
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

			std::optional<slab::mg::BaseType> Type(const LibraryElement& e, const std::string& name, std::string_view what) {
				const std::string type = e.Get("type");
				const slab::mg::BaseType base = slab::mg::ParseType(type);
				if (base == slab::mg::BaseType::Invalid) {
					Error(DiagnosticCode::ProviderInvalid, name, std::string(what) + " has unknown type '" + type + "'");
					return std::nullopt;
				}
				return base;
			}

			void Implementation(const LibraryElement& impl, const std::map<std::string, const LibraryElement*, std::less<>>& nodedefs,
				std::map<std::string, bool, std::less<>>& implemented) {
				if (impl.Get("target") != "brhlsl") return; // another target's implementation: not ours
				const Element at(*this, PathOf(impl));
				const std::string nodedefName = impl.Get("nodedef");
				const auto found = nodedefs.find(nodedefName);
				if (found == nodedefs.end()) {
					Error(DiagnosticCode::ProviderInvalid, impl.Get("name"),
						"implementation " + impl.Get("name") + " names node definition '" + nodedefName + "', which the library does not define");
					return;
				}
				if (implemented.contains(nodedefName)) {
					Error(DiagnosticCode::ProviderDuplicate, nodedefName, "node definition " + nodedefName + " has two brhlsl implementations");
					return;
				}
				implemented[nodedefName] = true;
				const LibraryElement& def = *found->second;
				slab::mg::ProviderRegistration p;
				p.name = nodedefName;
				p.shape = slab::mg::ProviderShape::Function;
				p.hlslFile = File(impl.Get("file"));
				p.hlslFunction = impl.Get("function");
				bool ok = true;
				if (impl.Get("file").empty() || p.hlslFunction.empty()) {
					Error(DiagnosticCode::ProviderInvalid, nodedefName, "implementation of " + nodedefName + " needs a file and a function");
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
					Error(DiagnosticCode::ProviderInvalid, nodedefName, "unknown brderivative '" + derivative + "'");
					ok = false;
				}
				for (const LibraryElement& child : def.children) {
					const Element atPort(*this, PathOf(def) + "/" + PathOf(child));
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
								Error(DiagnosticCode::ProviderInvalid, nodedefName, "input " + in.name + " has value '" + *value + "', not a " + child.Get("type"));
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
				const Element atDef(*this, PathOf(def));
				if (node.outputs.empty()) {
					Error(DiagnosticCode::ProviderInvalid, nodedefName, "node definition " + nodedefName + " has no output");
					ok = false;
				} else {
					p.type = node.outputs.front().type;
				}
				const std::string shape = def.Attr("brshape") ? def.Get("brshape") : impl.Get("brshape");
				if (!shape.empty()) {
					if (const std::optional<slab::mg::CustomSurfaceShape> parsed = slab::mg::ParseSurfaceShape(shape)) {
						node.surface = *parsed;
					} else {
						Error(DiagnosticCode::ProviderInvalid, nodedefName, "unknown brshape '" + shape + "'");
						ok = false;
					}
				} else if (node.IsSurface()) {
					Error(DiagnosticCode::ProviderInvalid, nodedefName, "surface node " + nodedefName + " declares no brshape");
					ok = false;
				}
				if (!ok) return;
				m_out.providers.push_back(std::move(p));
				m_out.nodes.push_back(std::move(node));
			}

			void External(const LibraryElement& e) {
				const Element at(*this, PathOf(e));
				std::string name;
				for (const LibraryElement& child : e.children) {
					if (child.name == "input" && child.Get("name") == "name") name = child.Get("value");
				}
				if (name.empty()) {
					Error(DiagnosticCode::ProviderInvalid, e.Get("name"), "br_external " + e.Get("name") + " has no name input");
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
					Error(DiagnosticCode::ProviderInvalid, name, "unknown brshape '" + shape + "' (host, function, view or stream)");
					ok = false;
				}
				if (const std::string* space = e.Attr("brspace")) {
					if (const std::optional<slab::mg::Space> parsed = slab::mg::ParseSpace(*space)) {
						p.type.space = *parsed;
					} else {
						Error(DiagnosticCode::ProviderInvalid, name, "unknown brspace '" + *space + "'");
						ok = false;
					}
				}
				if (const std::string* colorspace = e.Attr("colorspace")) {
					if (const std::optional<slab::mg::ColorSpace> parsed = slab::mg::ParseColorSpace(*colorspace)) {
						p.colorSpace = *parsed;
					} else {
						Error(DiagnosticCode::ProviderInvalid, name, "unknown colorspace '" + *colorspace + "'");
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
						Error(DiagnosticCode::ProviderInvalid, name,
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
						Error(DiagnosticCode::ProviderInvalid, name,
							"brrecord '" + *record + "' does not parse (\"field:type, ...\" with distinct names and record types)");
						ok = false;
					}
					if (p.shape != slab::mg::ProviderShape::ResourceView) {
						Error(DiagnosticCode::ProviderInvalid, name, "a brrecord list is a view (brshape=\"view\")");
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
			std::string m_path;
		};
	} // namespace

	const slab::mg::CustomNodeDef* ProviderLibrary::FindNode(std::string_view name) const {
		for (const slab::mg::CustomNodeDef& node : nodes) {
			if (node.name == name) return &node;
		}
		return nullptr;
	}

	ProviderLibrary BuildProviderLibrary(const LibraryElement& root, std::string_view shaderRoot, std::string_view origin) {
		ProviderLibrary out;
		out.origin = std::string(origin);
		LibraryParser(out, shaderRoot).Run(root);
		if (out.HasErrors()) {
			out.providers.clear();
			out.nodes.clear();
		}
		return out;
	}

	namespace {
		ProviderLibrary LoadFailed(const std::filesystem::path& path, const std::string& message) {
			ProviderLibrary out;
			out.origin = path.generic_string();
			Diagnostic d;
			d.severity = Severity::Error;
			d.code = DiagnosticCode::LoadFailed;
			d.message = out.origin + ": " + message;
			out.diagnostics.push_back(std::move(d));
			return out;
		}

		std::optional<std::string> ReadBytes(const std::filesystem::path& path) {
			std::ifstream file(path, std::ios::binary);
			if (!file) return std::nullopt;
			std::ostringstream bytes;
			bytes << file.rdbuf();
			return bytes.str();
		}
	} // namespace

	ProviderLibrary LoadProviderLibrary(const std::filesystem::path& path, std::string_view shaderRoot) {
		std::error_code ec;
		const bool document = std::filesystem::is_regular_file(path, ec);
		// With a reader (ORGMaterialsMtlx linked and installed): the document itself, through MaterialX.
		LibraryDocumentReader reader;
		{
			std::scoped_lock lock(DocumentReaderMutex());
			reader = DocumentReader();
		}
		if (reader && document) {
			std::string error;
			const std::optional<LibraryElement> root = reader(path, error);
			if (!root) return LoadFailed(path, "the provider library does not read (" + error + ")");
			return BuildProviderLibrary(*root, shaderRoot, path.generic_string());
		}
		// Without one: the serialized form beside it (MaterialsProviderLibraries writes it from the document through MaterialX).
		const std::filesystem::path serialized = SerializedLibraryPath(path);
		const std::optional<std::string> bytes = ReadBytes(serialized);
		if (!bytes) {
			return LoadFailed(path, document ? "the provider library has no serialized form (" + serialized.filename().generic_string() +
					", written by MaterialsProviderLibraries) and this build reads no MaterialX"
											 : "the provider library does not read");
		}
		std::string error;
		const std::optional<SerializedLibraryDocument> read = DeserializeLibraryDocument(*bytes, error);
		if (!read) return LoadFailed(path, serialized.filename().generic_string() + ": " + error);
		ProviderLibrary out = BuildProviderLibrary(read->root, shaderRoot, path.generic_string());
		if (document) {
			if (const std::optional<std::string> text = ReadBytes(path); text && LibrarySourceHash(*text) != read->sourceHash) {
				Diagnostic d;
				d.severity = Severity::Warning;
				d.code = DiagnosticCode::ProviderInvalid;
				d.message = out.origin + ": " + serialized.filename().generic_string() +
					" was written from another version of the document: rerun MaterialsProviderLibraries (the test "
					"MaterialsProviderLibrariesCheck fails until then)";
				out.diagnostics.push_back(std::move(d));
			}
		}
		return out;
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
