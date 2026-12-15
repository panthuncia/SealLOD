#pragma once

// External-value providers and the link (plan §3.3; Materials_Overhaul_OP0_Findings.md items 4 and 5;
// docs/material/Materials_Graph_IR.md §6). A provider is registered under a name with its type, space, version, domain,
// stages, requirements, determinism and fallback. Link binds each external declaration of a graph to a provider, states
// what happens where none fits (the declaration's default, its marker, or the proxy), records the names it could not bind
// (a later registration under one of them invalidates the program, findings item 4), and collects the requirements of each
// slice.

#include <array>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "SlabCore/MaterialGraph.h"

namespace slab::mg {

	enum class ProviderShape : uint8_t {
		Host = 0,       // a value the host computes per sample or per draw (geometric nodes, material.*, instance.*)
		Function,       // an HLSL function (a custom node's implementation, or a declared value a function computes)
		ResourceView,   // a texture or buffer another pass produces, read through a view registration
		GeometryStream, // a mesh vertex stream (geompropvalue)
	};
	enum class ProviderDomain : uint8_t {
		Surface = 0, // any visible or hit sample
		Field,       // any world position
		Screen,      // primary visibility only: never coverage or displacement
	};
	// Findings item 5: where a material's dynamic values live.
	enum class SlotClass : uint8_t {
		None = 0,
		PerFrameDynamic, // material.*: one value per material per frame
		PerInstance,     // instance.*: one value per instance
	};
	// A resource view's standard addressing (plan §3.3). The value is materialProviderView.hlsli's MATERIALS_VIEW_ADDRESSING_*.
	enum class ViewAddressing : uint8_t {
		WorldPlanar = 0, // a planar projection of the world position (the producer's state carries the U and V rows)
		Uv,              // UV set 0
		Screen,
		Instance,
		Invalid,
	};
	// "world-planar", "uv", "screen", "instance"; anything else Invalid.
	ViewAddressing ParseViewAddressing(std::string_view name);
	const char* ProviderShapeName(ProviderShape shape);
	const char* ProviderDomainName(ProviderDomain domain);

	// Sample requirements: what a slice needs from its consumer (plan §4.1 stage 5).
	enum RequirementBits : uint32_t {
		kRequirePosition = 1u << 0,
		kRequireNormal = 1u << 1,
		kRequireTangent = 1u << 2,
		kRequireTexcoord = 1u << 3,
		kRequireColor = 1u << 4,
		kRequireView = 1u << 5,        // view direction (world)
		kRequireViewTangent = 1u << 6, // view direction in the tangent frame
		kRequireTime = 1u << 7,
		kRequireInstance = 1u << 8,
		kRequireScreen = 1u << 9,
		kRequireGradients = 1u << 10,
	};
	// "position", "normal", "tangent", "texcoord", "color", "view", "view_tangent", "time", "instance", "screen", "gradients".
	std::optional<uint32_t> ParseRequirement(std::string_view name);

	struct RequirementSet {
		uint32_t bits = 0;
		std::vector<std::string> streams; // named vertex streams (uv1, color0, a geompropvalue's name), sorted, unique
		void Add(const RequirementSet& other);
		void AddStream(const std::string& stream);
		bool operator==(const RequirementSet&) const = default;
	};

	// The values one reference sample reads by name (MaterialReference.h): geometric values, streams, material.* and
	// instance.* values, field values. Space matrices are named "matrix.<from>_to_<to>" (object_to_world, ...).
	// One record of a record list as a fixture states it (OP9.2): its fields' values by name; a missing field reads the
	// consumer's default.
	using RecordValues = std::map<std::string, Value, std::less<>>;

	struct SampleInputs {
		std::map<std::string, Value, std::less<>> values;
		// Record lists at the sample (the reference's CPU twin of a record list provider reads these): absent, the list is empty
		// (count 0, every field its default), as on a frame the provider's resource is absent.
		std::map<std::string, std::vector<RecordValues>, std::less<>> lists;
		const Value* Find(std::string_view name) const {
			const auto it = values.find(name);
			return it == values.end() ? nullptr : &it->second;
		}
	};

	// A record list's field (OP9.2; plan §11.5 "Record lists"): a name and a type, at a word offset in the record. Records are
	// rows of four 32-bit words; LayoutRecord places the fields.
	struct RecordField {
		std::string name;
		BaseType type = BaseType::Invalid;
		uint32_t word = 0; // offset in 32-bit words from the record's first word (LayoutRecord)
		bool operator==(const RecordField&) const = default;
	};
	// The words a field takes: 1 for float, integer and boolean; 2, 3, 4 for vector2, vector3 and color3, vector4 and color4; 4 for
	// a texture handle (filename: descriptor index, sampler index, streaming texture id, packed role bits, as
	// MaterialBindingSpanEntry). 0 for a type a record cannot hold.
	uint32_t RecordFieldWords(BaseType type);
	// Places the fields in order, each at the next word offset where it does not cross a four-word row (a handle starts a row),
	// and returns the record's stride in rows (at least 1). Throws std::invalid_argument for a type a record cannot hold.
	uint32_t LayoutRecord(std::vector<RecordField>& fields);
	// "center:vector2, radius:float, texture:filename" (a provider library's brrecord); nullopt when a pair does not parse, a
	// name repeats or a type is not one a record holds. The words are laid out.
	std::optional<std::vector<RecordField>> ParseRecordSchema(std::string_view text);
	std::string FormatRecordSchema(const std::vector<RecordField>& fields);

	struct ProviderRegistration {
		std::string name; // exact, or a prefix pattern "material.*"
		ValueType type;   // with its space
		bool anyType = false; // takes the declaration's type (material.*, instance.*, geomcolor's streams)
		ColorSpace colorSpace = kWorkingColorSpace; // the space its colour values are in
		uint32_t version = 1;                       // enters program identity
		ProviderShape shape = ProviderShape::Host;
		ProviderDomain domain = ProviderDomain::Surface;
		uint32_t stages = kSliceAll;
		RequirementSet requirements;
		bool deterministic = true;      // same inputs, same value within a frame
		bool timeDependent = false;     // changes from frame to frame without a material edit
		bool footprintFiltered = false; // filters over the sample footprint itself
		bool providesGradient = false;  // returns its own screen gradients
		bool previousFrame = false;     // reads the previous frame's resource (temporal)
		SlotClass slotClass = SlotClass::None;
		std::string fallbackResource; // ResourceView: what a sample reads when the producer did not run (required)
		// ResourceView: the export the view reads (the producer's published name), its texel encoding and its addressing
		// ("world-planar", "uv", "screen", "instance"; plan §3.3). OP8.3 generates world-planar and uv (materialProviderView.hlsli);
		// screen and instance are carried but report at generation.
		std::string exportName;
		std::string encoding;
		std::string addressing;
		// ResourceView: the producer's state buffer (StructuredBuffer<uint4>: [0].x available this frame, [1] and [2] the planar
		// U and V rows for world-planar), read each sample to choose the export or the fallback (OP8.3).
		std::string stateResource;
		// Resource sets its implementation reads beyond the program host: names a host maps to the resources the passes running
		// a program that binds it declare (OP8.2; Materials_Overhaul_Plan.md §11.4), e.g. "terrain.sampling".
		std::vector<std::string> resources;
		// ResourceView with a record schema: a record list (OP9.2). Its `type` is integer (the count); br_list_count and br_list_get
		// read it, a br_external does not. Its export is a StructuredBuffer<uint4>: per cell of its addressing, a header row
		// (first record row, count), and the records, `recordStride` rows each. Its state's [3].xy is the cell grid (world-planar:
		// the planar coordinate in [0, 1]^2 split into x by y cells; uv: UV set 0 likewise). No fallback resource: without the
		// export or the state, or outside [0, 1]^2, the list is empty (materialProviderView.hlsli MaterialsListOpen).
		std::vector<RecordField> record;
		uint32_t recordStride = 0; // rows, from LayoutRecord
		bool IsRecordList() const { return !record.empty(); }
		const RecordField* FindField(std::string_view field) const {
			for (const RecordField& f : record) {
				if (f.name == field) {
					return &f;
				}
			}
			return nullptr;
		}
		std::string hlslFile; // Function: the implementation
		std::string hlslFunction;
		// The CPU twin the reference calls; empty: the reference reads SampleInputs under the declaration's name.
		std::function<bool(std::string_view name, const SampleInputs& sample, Value& out)> cpuTwin;
	};

	class ProviderRegistry {
	public:
		// Registers a provider. Diagnostics: ProviderInvalid (no name, no type, a view without fallback, a function without an
		// implementation), ProviderDuplicate (the name is taken). A rejected registration changes nothing.
		std::vector<Diagnostic> Register(ProviderRegistration registration);
		// The exact registration, else the longest matching prefix pattern.
		std::shared_ptr<const ProviderRegistration> Find(std::string_view name) const;
		std::vector<std::string> Names() const;
		uint64_t Generation() const { return m_generation; } // increments on every registration

	private:
		std::vector<std::shared_ptr<const ProviderRegistration>> m_providers;
		uint64_t m_generation = 0;
	};

	// Whether a registration name (exact or "prefix.*") matches a declaration name.
	bool ProviderNameMatches(std::string_view registration, std::string_view name);

	// The view direction (MaterialX viewdirection in world space; language reference §1.5): the unit vector from the camera to
	// the sample. Named like the geometric names (Pworld, Nworld). A host without a camera leaves it unbound (the default, zero).
	inline constexpr const char* kViewDirectionWorld = "Vworld";

	// The host's built-in providers: the geometric and application nodes' canonical names (GeometricName: Pobject, Pworld,
	// Nworld, Tworld, Tworld1, Bworld, uv0..uv3, color0..color1, time, frame), the view direction (Vworld), material.*
	// (per-frame dynamic) and instance.* (per instance).
	void RegisterHostProviders(ProviderRegistry& registry);

	enum class BindingState : uint8_t {
		Unread = 0, // no slice reads the declaration
		Bound,      // the provider supplies it
		Missing,    // no provider: the default (or marker; or proxy for required)
		Rejected,   // a provider exists but does not fit (type, space, stage, domain): the default
		Deferred,   // a geometry stream: bound at instance registration, the default if the mesh lacks it
	};
	const char* BindingStateName(BindingState state);

	struct Binding {
		uint32_t decl = kInvalid;
		std::array<BindingState, kSliceCount> slice{}; // per Slice
		std::shared_ptr<const ProviderRegistration> provider; // null unless some slice is Bound
		ColorSpace sourceColorSpace = kWorkingColorSpace; // what the link decodes the provider's colours from
		bool marker = false; // the debug view marks the default
		BindingState State(Slice s) const { return slice[static_cast<uint32_t>(s)]; }
	};

	struct LinkResult {
		std::vector<Binding> bindings; // per declaration
		std::vector<std::shared_ptr<const ProviderRegistration>> customProviders; // per custom definition: the registered function, or null
		std::vector<std::string> unboundNames; // sorted, unique: names whose registration invalidates this program
		std::array<RequirementSet, kSliceCount> requirements;
		std::vector<std::pair<std::string, uint32_t>> boundVersions; // provider name, version: part of program identity
		std::vector<Diagnostic> diagnostics;
		bool proxy = false; // the material renders as its proxy (a required value is missing, a custom node is unresolved)
		bool HasErrors() const { return slab::mg::HasErrors(diagnostics); }
		// Whether a registration under `registrationName` (exact or a pattern) would change this link.
		bool InvalidatedBy(std::string_view registrationName) const;
	};

	LinkResult Link(const MaterialGraph& graph, const ProviderRegistry& registry);

} // namespace slab::mg
