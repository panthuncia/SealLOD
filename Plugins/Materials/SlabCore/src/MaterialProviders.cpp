#include "SlabCore/MaterialProviders.h"

#include <algorithm>
#include <stdexcept>

namespace slab::mg {

	const char* ProviderShapeName(ProviderShape shape) {
		switch (shape) {
		case ProviderShape::Host: return "host";
		case ProviderShape::Function: return "function";
		case ProviderShape::ResourceView: return "view";
		case ProviderShape::GeometryStream: return "stream";
		}
		return "?";
	}

	ViewAddressing ParseViewAddressing(std::string_view name) {
		if (name == "world-planar") return ViewAddressing::WorldPlanar;
		if (name == "uv") return ViewAddressing::Uv;
		if (name == "screen") return ViewAddressing::Screen;
		if (name == "instance") return ViewAddressing::Instance;
		return ViewAddressing::Invalid;
	}

	uint32_t RecordFieldWords(BaseType type) {
		switch (type) {
		case BaseType::Float:
		case BaseType::Integer:
		case BaseType::Boolean: return 1;
		case BaseType::Vector2: return 2;
		case BaseType::Vector3:
		case BaseType::Color3: return 3;
		case BaseType::Vector4:
		case BaseType::Color4:
		case BaseType::Filename:
		case BaseType::TextureArray:
		case BaseType::Texture3D:
		case BaseType::TextureCube: return 4; // a handle: a binding span entry's four words
		default: return 0;
		}
	}

	uint32_t LayoutRecord(std::vector<RecordField>& fields) {
		uint32_t word = 0;
		for (RecordField& f : fields) {
			const uint32_t n = RecordFieldWords(f.type);
			if (n == 0) {
				throw std::invalid_argument("record field " + f.name + ": a record cannot hold " + TypeName(f.type));
			}
			if ((word % 4u) + n > 4u) {
				word = (word + 3u) & ~3u;
			}
			f.word = word;
			word += n;
		}
		return std::max(1u, (word + 3u) / 4u);
	}

	std::optional<std::vector<RecordField>> ParseRecordSchema(std::string_view text) {
		std::vector<RecordField> fields;
		const auto trim = [](std::string_view v) {
			while (!v.empty() && (v.front() == ' ' || v.front() == '\t' || v.front() == '\n' || v.front() == '\r')) {
				v.remove_prefix(1);
			}
			while (!v.empty() && (v.back() == ' ' || v.back() == '\t' || v.back() == '\n' || v.back() == '\r')) {
				v.remove_suffix(1);
			}
			return v;
		};
		size_t at = 0;
		while (at <= text.size()) {
			const size_t comma = std::min(text.find(',', at), text.size());
			const std::string_view pair = trim(text.substr(at, comma - at));
			at = comma + 1;
			if (pair.empty()) {
				if (comma == text.size()) {
					break;
				}
				return std::nullopt;
			}
			const size_t colon = pair.find(':');
			if (colon == std::string_view::npos) {
				return std::nullopt;
			}
			RecordField f;
			f.name = std::string(trim(pair.substr(0, colon)));
			f.type = ParseType(trim(pair.substr(colon + 1)));
			if (f.name.empty() || RecordFieldWords(f.type) == 0) {
				return std::nullopt;
			}
			for (const RecordField& g : fields) {
				if (g.name == f.name) {
					return std::nullopt;
				}
			}
			fields.push_back(std::move(f));
		}
		if (fields.empty()) {
			return std::nullopt;
		}
		LayoutRecord(fields);
		return fields;
	}

	std::string FormatRecordSchema(const std::vector<RecordField>& fields) {
		std::string s;
		for (const RecordField& f : fields) {
			s += (s.empty() ? "" : ", ") + f.name + ":" + TypeName(f.type);
		}
		return s;
	}

	const char* ProviderDomainName(ProviderDomain domain) {
		switch (domain) {
		case ProviderDomain::Surface: return "Surface";
		case ProviderDomain::Field: return "Field";
		case ProviderDomain::Screen: return "Screen";
		}
		return "?";
	}

	const char* BindingStateName(BindingState state) {
		switch (state) {
		case BindingState::Unread: return "unread";
		case BindingState::Bound: return "bound";
		case BindingState::Missing: return "missing";
		case BindingState::Rejected: return "rejected";
		case BindingState::Deferred: return "deferred";
		}
		return "?";
	}

	std::optional<uint32_t> ParseRequirement(std::string_view name) {
		static constexpr std::pair<std::string_view, uint32_t> kNames[] = {
			{ "position", kRequirePosition }, { "normal", kRequireNormal }, { "tangent", kRequireTangent }, { "texcoord", kRequireTexcoord },
			{ "color", kRequireColor }, { "view", kRequireView }, { "view_tangent", kRequireViewTangent }, { "time", kRequireTime },
			{ "instance", kRequireInstance }, { "screen", kRequireScreen }, { "gradients", kRequireGradients },
		};
		for (const auto& [n, bit] : kNames) {
			if (n == name) {
				return bit;
			}
		}
		return std::nullopt;
	}

	void RequirementSet::AddStream(const std::string& stream) {
		const auto it = std::lower_bound(streams.begin(), streams.end(), stream);
		if (it == streams.end() || *it != stream) {
			streams.insert(it, stream);
		}
	}

	void RequirementSet::Add(const RequirementSet& other) {
		bits |= other.bits;
		for (const std::string& s : other.streams) {
			AddStream(s);
		}
	}

	bool ProviderNameMatches(std::string_view registration, std::string_view name) {
		if (registration.size() >= 2 && registration.substr(registration.size() - 2) == ".*") {
			const std::string_view prefix = registration.substr(0, registration.size() - 1); // keeps the dot
			return name.size() > prefix.size() && name.substr(0, prefix.size()) == prefix;
		}
		return registration == name;
	}

	// --- Registry -------------------------------------------------------------------------------------------------------

	std::vector<Diagnostic> ProviderRegistry::Register(ProviderRegistration r) {
		std::vector<Diagnostic> out;
		const auto invalid = [&](DiagnosticCode code, std::string message) {
			Diagnostic d;
			d.severity = Severity::Error;
			d.code = code;
			d.nodeName = r.name;
			d.message = std::move(message);
			out.push_back(std::move(d));
		};
		if (r.name.empty()) {
			invalid(DiagnosticCode::ProviderInvalid, "a provider without a name");
		}
		if (!r.anyType && r.type.base == BaseType::Invalid && !r.IsRecordList()) {
			invalid(DiagnosticCode::ProviderInvalid, "provider " + r.name + " has no type");
		}
		if (r.IsRecordList()) {
			// A record list (OP9.2): a view over an export and a state, laid out here; an empty list is its fallback.
			if (r.shape != ProviderShape::ResourceView) {
				invalid(DiagnosticCode::ProviderInvalid, "record list " + r.name + " is not a resource view");
			}
			if (r.exportName.empty() || r.stateResource.empty()) {
				invalid(DiagnosticCode::ProviderInvalid, "record list " + r.name + " has no export or no state resource");
			}
			try {
				r.recordStride = LayoutRecord(r.record);
			} catch (const std::invalid_argument& e) {
				invalid(DiagnosticCode::ProviderInvalid, "record list " + r.name + ": " + e.what());
			}
			r.type = { BaseType::Integer, Space::None };
			r.anyType = false;
		} else if (r.shape == ProviderShape::ResourceView && r.fallbackResource.empty()) {
			invalid(DiagnosticCode::ProviderInvalid, "view " + r.name + " has no fallback resource");
		}
		if (r.shape == ProviderShape::Function && r.hlslFunction.empty()) {
			invalid(DiagnosticCode::ProviderInvalid, "function provider " + r.name + " has no implementation");
		}
		if ((r.stages & kSliceAll) == 0) {
			invalid(DiagnosticCode::ProviderInvalid, "provider " + r.name + " serves no stage");
		}
		if (r.domain == ProviderDomain::Screen) {
			r.stages &= ~(kSliceCoverage | kSliceDisplacement);
			r.requirements.bits |= kRequireScreen;
		}
		for (const auto& p : m_providers) {
			if (p->name == r.name) {
				invalid(DiagnosticCode::ProviderDuplicate, "provider " + r.name + " is registered already");
			}
		}
		if (HasErrors(out)) {
			return out;
		}
		std::sort(r.requirements.streams.begin(), r.requirements.streams.end());
		m_providers.push_back(std::make_shared<const ProviderRegistration>(std::move(r)));
		++m_generation;
		return out;
	}

	std::shared_ptr<const ProviderRegistration> ProviderRegistry::Find(std::string_view name) const {
		std::shared_ptr<const ProviderRegistration> best;
		for (const auto& p : m_providers) {
			if (p->name == name) {
				return p;
			}
			if (ProviderNameMatches(p->name, name) && (!best || p->name.size() > best->name.size())) {
				best = p;
			}
		}
		return best;
	}

	std::vector<std::string> ProviderRegistry::Names() const {
		std::vector<std::string> names;
		for (const auto& p : m_providers) {
			names.push_back(p->name);
		}
		std::sort(names.begin(), names.end());
		return names;
	}

	void RegisterHostProviders(ProviderRegistry& registry) {
		const auto add = [&](std::string name, ValueType type, ProviderDomain domain, uint32_t requirements, std::string stream = {}) {
			ProviderRegistration r;
			r.name = std::move(name);
			r.type = type;
			r.domain = domain;
			r.requirements.bits = requirements;
			if (!stream.empty()) {
				r.requirements.streams.push_back(std::move(stream));
			}
			registry.Register(std::move(r));
		};
		for (Space space : { Space::Object, Space::World, Space::Model }) {
			add(GeometricName(Op::Position, space, 0), { BaseType::Vector3, space }, ProviderDomain::Field, kRequirePosition);
			add(GeometricName(Op::Normal, space, 0), { BaseType::Vector3, space }, ProviderDomain::Surface, kRequireNormal);
			for (int32_t index = 0; index < 4; ++index) {
				const std::string uv = index == 0 ? std::string() : "uv" + std::to_string(index);
				add(GeometricName(Op::Tangent, space, index), { BaseType::Vector3, space }, ProviderDomain::Surface, kRequireTangent | kRequireNormal, uv);
				add(GeometricName(Op::Bitangent, space, index), { BaseType::Vector3, space }, ProviderDomain::Surface, kRequireTangent | kRequireNormal, uv);
			}
		}
		add(kViewDirectionWorld, { BaseType::Vector3, Space::World }, ProviderDomain::Surface, kRequireView | kRequirePosition);
		for (int32_t index = 0; index < 4; ++index) {
			add(GeometricName(Op::Texcoord, Space::None, index), { BaseType::Vector2, Space::None }, ProviderDomain::Surface, kRequireTexcoord,
				index == 0 ? std::string() : "uv" + std::to_string(index));
		}
		for (int32_t index = 0; index < 2; ++index) {
			// Vertex colours are stored linear (the importer decodes them); a geomcolor node's colorspace says otherwise per node.
			ProviderRegistration r;
			r.name = GeometricName(Op::Geomcolor, Space::None, index);
			r.type = { BaseType::Color4, Space::None };
			r.anyType = true; // geomcolor has float, color3 and color4 definitions: the stream's leading components
			r.requirements.bits = kRequireColor;
			r.requirements.streams.push_back(r.name);
			registry.Register(std::move(r));
		}
		{
			ProviderRegistration time;
			time.name = "time";
			time.type = { BaseType::Float, Space::None };
			time.domain = ProviderDomain::Field;
			time.timeDependent = true;
			time.slotClass = SlotClass::PerFrameDynamic;
			time.requirements.bits = kRequireTime;
			registry.Register(time);
			time.name = "frame";
			registry.Register(std::move(time));
		}
		{
			ProviderRegistration material;
			material.name = "material.*";
			material.anyType = true;
			material.domain = ProviderDomain::Field;
			material.slotClass = SlotClass::PerFrameDynamic;
			registry.Register(std::move(material));
			ProviderRegistration instance;
			instance.name = "instance.*";
			instance.anyType = true;
			instance.domain = ProviderDomain::Field;
			instance.slotClass = SlotClass::PerInstance;
			instance.requirements.bits = kRequireInstance;
			registry.Register(std::move(instance));
		}
	}

	// --- Link -----------------------------------------------------------------------------------------------------------

	bool LinkResult::InvalidatedBy(std::string_view registrationName) const {
		return std::any_of(unboundNames.begin(), unboundNames.end(), [&](const std::string& n) { return ProviderNameMatches(registrationName, n); });
	}

	namespace {
		bool IsColor(BaseType t) { return t == BaseType::Color3 || t == BaseType::Color4; }
	} // namespace

	LinkResult Link(const MaterialGraph& graph, const ProviderRegistry& registry) {
		LinkResult result;
		const SliceAnalysis slices = AnalyzeSlices(graph);
		const auto slicesOf = [&](uint32_t function, NodeId node) -> uint32_t {
			const std::vector<uint32_t>& s = function == kInvalid ? slices.nodeSlices : slices.functionSlices[function];
			return node < s.size() ? s[node] : 0u;
		};
		const auto report = [&](Severity severity, DiagnosticCode code, uint32_t function, NodeId node, std::string name, std::string message) {
			Diagnostic d;
			d.severity = severity;
			d.code = code;
			d.function = function;
			d.node = node;
			d.nodeName = std::move(name);
			d.message = std::move(message);
			result.diagnostics.push_back(std::move(d));
		};
		std::vector<std::string> unbound;

		for (uint32_t i = 0; i < graph.externals.size(); ++i) {
			const ExternalDecl& e = graph.externals[i];
			Binding b;
			b.decl = i;
			const uint32_t read = slicesOf(e.function, e.node);
			if (read == 0) {
				result.bindings.push_back(std::move(b));
				continue;
			}
			const auto setRead = [&](BindingState state) {
				for (uint32_t s = 0; s < kSliceCount; ++s) {
					if (read & (1u << s)) {
						b.slice[s] = state;
					}
				}
			};
			const std::shared_ptr<const ProviderRegistration> p = registry.Find(e.name);
			if (!p) {
				unbound.push_back(e.name);
				if (e.origin == ExternalOrigin::GeomProp) {
					setRead(BindingState::Deferred);
					for (uint32_t s = 0; s < kSliceCount; ++s) {
						if (read & (1u << s)) {
							result.requirements[s].AddStream(e.name);
						}
					}
					report(Severity::Note, DiagnosticCode::DeferredStream, e.function, e.node, e.name,
						"mesh stream " + e.name + ": its presence is checked when an instance registers; the default where it is absent");
				} else {
					setRead(BindingState::Missing);
					switch (e.missing) {
					case MissingPolicy::Default:
						report(Severity::Warning, DiagnosticCode::MissingProvider, e.function, e.node, e.name, "no provider for " + e.name + ": its default");
						break;
					case MissingPolicy::Marker:
						b.marker = true;
						report(Severity::Warning, DiagnosticCode::MissingProvider, e.function, e.node, e.name,
							"no provider for " + e.name + ": its default, marked");
						break;
					case MissingPolicy::Required:
						result.proxy = true;
						report(Severity::Error, DiagnosticCode::RequiredMissing, e.function, e.node, e.name,
							"no provider for required " + e.name + ": the material renders as its proxy");
						break;
					}
				}
				result.bindings.push_back(std::move(b));
				continue;
			}
			if (e.read != ExternalRead::Value || p->IsRecordList()) {
				// A record list read (OP9.2) binds only to a record list, and a value only to a value provider; a field read names a
				// field of the provider's schema, of the read's type.
				std::string why;
				if (e.read == ExternalRead::Value) {
					why = "provider " + p->name + " is a record list, read through br_list_count and br_list_get";
				} else if (!p->IsRecordList()) {
					why = "provider " + p->name + " is not a record list";
				} else if (e.read == ExternalRead::ListField) {
					const RecordField* f = p->FindField(e.field);
					if (!f) {
						why = "record list " + p->name + " has no field " + e.field;
					} else if (f->type != e.type.base) {
						why = "field " + e.field + " of " + p->name + " is " + TypeName(f->type) + ", the read " + TypeName(e.type.base);
					}
				}
				if (!why.empty()) {
					setRead(BindingState::Rejected);
					report(Severity::Error, DiagnosticCode::ProviderTypeMismatch, e.function, e.node, e.name, why + ": the default");
					result.bindings.push_back(std::move(b));
					continue;
				}
			} else if (!p->anyType && p->type.base != e.type.base) {
				setRead(BindingState::Rejected);
				report(Severity::Error, DiagnosticCode::ProviderTypeMismatch, e.function, e.node, e.name,
					"provider " + p->name + " is " + TypeName(p->type.base) + ", the declaration " + TypeName(e.type.base) + ": the default");
				result.bindings.push_back(std::move(b));
				continue;
			}
			if (!p->anyType && e.type.space != Space::None && p->type.space != Space::None && p->type.space != e.type.space) {
				setRead(BindingState::Rejected);
				report(Severity::Warning, DiagnosticCode::ProviderSpaceMismatch, e.function, e.node, e.name,
					"provider " + p->name + " is in " + SpaceName(p->type.space) + " space, the declaration " + SpaceName(e.type.space) + ": the default");
				result.bindings.push_back(std::move(b));
				continue;
			}
			bool bound = false;
			for (uint32_t s = 0; s < kSliceCount; ++s) {
				if (!(read & (1u << s))) {
					continue;
				}
				const Slice slice = static_cast<Slice>(s);
				if (p->domain == ProviderDomain::Screen && slice != Slice::Surface) {
					b.slice[s] = BindingState::Rejected;
					report(Severity::Error, DiagnosticCode::StageViolation, e.function, e.node, e.name,
						std::string("the ") + SliceName(slice) + " slice reads " + e.name + ", a Screen-domain value (primary visibility only)");
					continue;
				}
				if (!(p->stages & (1u << s))) {
					b.slice[s] = BindingState::Rejected;
					report(Severity::Warning, DiagnosticCode::ProviderStageExcluded, e.function, e.node, e.name,
						"provider " + p->name + " does not serve the " + SliceName(slice) + " slice: the default there");
					continue;
				}
				b.slice[s] = BindingState::Bound;
				bound = true;
				result.requirements[s].Add(p->requirements);
			}
			if (bound) {
				b.provider = p;
				result.boundVersions.emplace_back(p->name, p->version);
				if (IsColor(e.type.base)) {
					// The declaring node's colorspace wins (it states what the data is); else the provider's.
					b.sourceColorSpace = e.colorSpace != kWorkingColorSpace ? e.colorSpace : p->colorSpace;
					if (e.colorSpace != kWorkingColorSpace && p->colorSpace != kWorkingColorSpace && e.colorSpace != p->colorSpace) {
						report(Severity::Warning, DiagnosticCode::ColorConversion, e.function, e.node, e.name,
							std::string("the node says ") + ColorSpaceName(e.colorSpace) + ", provider " + p->name + " " + ColorSpaceName(p->colorSpace)
								+ ": decoded from the node's");
					} else if (!IsIdentityColorSpace(b.sourceColorSpace)) {
						report(Severity::Note, DiagnosticCode::ColorConversion, e.function, e.node, e.name,
							std::string("decoded from ") + ColorSpaceName(b.sourceColorSpace));
					}
				}
			}
			result.bindings.push_back(std::move(b));
		}

		// Custom nodes: their implementation and requirements.
		result.customProviders.resize(graph.customDefs.size());
		std::vector<uint32_t> customSlices(graph.customDefs.size(), 0u);
		for (uint32_t f = 0; f <= graph.functions.size(); ++f) {
			const uint32_t function = f == graph.functions.size() ? kInvalid : f;
			const GraphBody& body = graph.Body(function);
			for (NodeId id = 0; id < body.nodes.size(); ++id) {
				if (body.nodes[id].cls == NodeClass::Custom && body.nodes[id].def < customSlices.size()) {
					customSlices[body.nodes[id].def] |= slicesOf(function, id);
				}
			}
		}
		for (uint32_t c = 0; c < graph.customDefs.size(); ++c) {
			const CustomNodeDef& def = graph.customDefs[c];
			if (customSlices[c] == 0) {
				continue;
			}
			RequirementSet req;
			for (const std::string& r : def.requirements) {
				const std::optional<uint32_t> bit = ParseRequirement(r);
				if (!bit) {
					report(Severity::Error, DiagnosticCode::CustomUnresolved, kInvalid, kInvalid, def.name, def.name + ": unknown requirement " + r);
					result.proxy = true;
					continue;
				}
				req.bits |= *bit;
			}
			if (def.hlslFile.empty()) {
				const std::shared_ptr<const ProviderRegistration> p = registry.Find(def.name);
				if (!p || p->shape != ProviderShape::Function) {
					unbound.push_back(def.name);
					result.proxy = true;
					report(Severity::Error, DiagnosticCode::CustomUnresolved, kInvalid, kInvalid, def.name,
						def.name + " has no implementation and no registered function provider: the material renders as its proxy");
					continue;
				}
				result.customProviders[c] = p;
				result.boundVersions.emplace_back(p->name, p->version);
				req.Add(p->requirements);
			}
			for (uint32_t s = 0; s < kSliceCount; ++s) {
				if (customSlices[c] & (1u << s)) {
					result.requirements[s].Add(req);
				}
			}
		}

		std::sort(unbound.begin(), unbound.end());
		unbound.erase(std::unique(unbound.begin(), unbound.end()), unbound.end());
		result.unboundNames = std::move(unbound);
		std::sort(result.boundVersions.begin(), result.boundVersions.end());
		result.boundVersions.erase(std::unique(result.boundVersions.begin(), result.boundVersions.end()), result.boundVersions.end());
		return result;
	}

} // namespace slab::mg
