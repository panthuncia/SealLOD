#pragma once
// Provider libraries (Materials_Overhaul_Plan.md §11.4, OP8.2; owner answer Q4 (a)): how a module that does not link the
// materials module declares the providers its HLSL implements. A module ships a provider library, a MaterialX document, beside
// its shaders; the host passes its path to RegisterProviderLibrary, which loads it into the module's registry (Providers()).
// No module links or includes another: the library is data, and the host only routes paths.
//
// A provider library holds, under <materialx>:
//   - Function providers: a <nodedef> (its inputs, outputs and brshape, as a custom node's; brlib README) with an
//     <implementation target="brhlsl"> naming its HLSL `file` (under the shader root the host passes) and `function`. A graph's
//     custom node of the definition's name with no file of its own binds to it by name (slab::mg::Link).
//   - External-value providers: a <br_external> with `type` and its `name` input (the declaration name it provides, as
//     a consumer's br_external names it), its shape in `brshape` ("host", "function", "view", "stream").
// Each carries the provider contract's terms (plan §3.3) as attributes, on the implementation or the br_external:
//     brrequires      requirement names, comma-separated (MaterialProviders.h ParseRequirement)
//     brstages        "surface,coverage", "all" (slab::mg::ParseStages)
//     brdomain        "surface" (default), "field", "screen"
//     brversion       a positive integer (default 1): enters the identity of every program that binds it
//     brdeterministic "true" (default) or "false"; brtimedependent, brfootprint, brgradient, brprevious: "true" or "false"
//     brresources     resource sets its implementation reads, comma-separated (ProviderRegistration::resources): names the
//                     host maps to resources declared on the passes that run programs binding it
//     brslot          "perframe" or "perinstance" (a host value's slot class)
//     brspace, colorspace   the value's space and colour space
//     brfallback, brexport, brencoding, braddressing   a view's fallback resource, export, texel encoding and addressing
//     brfile, brfunction    a br_external of shape "function": its HLSL (under the shader root)
//     brstate         a view's state buffer
//     brrecord        a record list (OP9.2): a view whose export holds records, "field:type, ..." (float, integer, boolean,
//                     vector2-4, color3-4, and filename for a texture handle). Its `type` is integer and may be left out; graphs
//                     read it with br_list_count and br_list_get (brlib), not br_external. No brfallback.
// Reading (W88, OP9.7b): the module does not link MaterialX and reads no XML. A library reaches it as its document's elements
// (LibraryElement), which only MaterialX reads from the .mtlx:
//   - offline, the tool MaterialsProviderLibraries (ORGMaterialsMtlx) reads the document through MaterialX and writes the
//     elements beside it, <library>.mtlx.bin (SerializeLibraryDocument; checked in beside the document and staged with it; the
//     test MaterialsProviderLibrariesCheck fails while one differs from the tool's output, and checks that both forms give the
//     same library);
//   - at run time, LoadProviderLibrary reads that serialized form, or, when ORGMaterialsMtlx is linked and its reader installed
//     (materials::mtlx::InstallLibraryDocumentReader), the document itself through MaterialX.
// The elements and attributes above are interpreted, others ignored. MaterialX's reading rules hold: XIncludes are read, an
// element whose name repeats a sibling's is dropped, the document is not upgraded. MaterialsMtlxValidate runs MaterialX's
// validate() over a library in the host's tests. A host may also build a library's elements in code (BuildProviderLibrary).
//
// Late registration (§11.4): a program's link records the names it could not bind (CompileResult::unboundNames). Registering a
// library tells the registry's listeners which names it added; a host recompiles exactly the programs whose unbound names one
// of them matches (ProviderDependents) and rebinds their rows. Hosts register their libraries before their preprocess compiles
// anything, so a warm run compiles nothing.
//
// CPU-only and free of renderer types. Thread-safe where stated.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "SlabCore/MaterialGraph.h"
#include "SlabCore/MaterialProviders.h"

namespace materials {

	// One library, read but not registered.
	struct ProviderLibrary {
		std::string origin; // its path, for diagnostics
		std::vector<slab::mg::ProviderRegistration> providers;
		// The node definitions of its Function providers as custom node definitions (no file: they bind by name), for a host that
		// builds graphs calling them.
		std::vector<slab::mg::CustomNodeDef> nodes;
		// Reading and parsing (LoadFailed, ProviderInvalid); warnings for skips. A message names the library and the element by its
		// path ("rain.mtlx: nodedef ND_rain/input depth: ...").
		std::vector<slab::mg::Diagnostic> diagnostics;
		bool HasErrors() const { return slab::mg::HasErrors(diagnostics); }
		const slab::mg::CustomNodeDef* FindNode(std::string_view name) const;
	};

	// A library document's element: its category ("materialx", "nodedef", "br_external", ...), its attributes in document order
	// (its name among them, as "name") and its child elements. Text and comments are not kept.
	struct LibraryElement {
		std::string name;
		std::vector<std::pair<std::string, std::string>> attributes;
		std::vector<LibraryElement> children;
		const std::string* Attr(std::string_view key) const;
		std::string Get(std::string_view key) const;
		bool operator==(const LibraryElement&) const = default;
	};

	// The serialized form (magic BRPL): the version, the hash of the document it was written from (LibrarySourceHash) and the
	// elements. Another version does not read (rewrite it with MaterialsProviderLibraries).
	// 1: OP9.7b.
	inline constexpr uint32_t kSerializedLibraryVersion = 1;
	// <library>.mtlx's serialized form is <library>.mtlx.bin.
	inline constexpr std::string_view kSerializedLibrarySuffix = ".bin";
	std::filesystem::path SerializedLibraryPath(const std::filesystem::path& library);
	// FNV-1a over the document's text, carriage returns skipped.
	uint64_t LibrarySourceHash(std::string_view text);
	std::string SerializeLibraryDocument(const LibraryElement& root, uint64_t sourceHash);
	struct SerializedLibraryDocument {
		LibraryElement root;
		uint64_t sourceHash = 0;
	};
	// nullopt with `error` set when the bytes are not a serialized library of this version.
	std::optional<SerializedLibraryDocument> DeserializeLibraryDocument(std::string_view bytes, std::string& error);

	// Reads a document's elements from a .mtlx (nullopt with `error` set when it does not read). ORGMaterialsMtlx's
	// materials::mtlx::ReadLibraryDocument, installed by materials::mtlx::InstallLibraryDocumentReader. Process-wide.
	using LibraryDocumentReader = std::function<std::optional<LibraryElement>(const std::filesystem::path& path, std::string& error)>;
	void SetLibraryDocumentReader(LibraryDocumentReader reader);
	bool HasLibraryDocumentReader();

	// Interprets a library's elements. `shaderRoot` is the include prefix its implementation files resolve under ("TerrainHost/"):
	// a provider's hlslFile is shaderRoot + file. `origin` names it in diagnostics. A library with an error registers nothing.
	ProviderLibrary BuildProviderLibrary(const LibraryElement& root, std::string_view shaderRoot, std::string_view origin = {});
	// Reads one from its document's path: through the installed reader when there is one and the document exists, else from its
	// serialized form (a warning when the document beside it has changed since). LoadFailed when neither reads.
	ProviderLibrary LoadProviderLibrary(const std::filesystem::path& path, std::string_view shaderRoot);

	// A registry that grows: copy-on-write snapshots for compiles on any thread, and listeners told of each registration.
	// Thread-safe.
	class ProviderSet {
	  public:
		// What a registration added: the provider names, and why nothing was (all or nothing per call).
		struct Registered {
			std::vector<std::string> names;
			std::vector<slab::mg::Diagnostic> diagnostics;
			bool Ok() const { return !slab::mg::HasErrors(diagnostics); }
		};
		using Listener = std::function<void(const std::vector<std::string>& names)>;

		ProviderSet();
		// The registry as of now: a program compiles and generates against one snapshot.
		std::shared_ptr<const slab::mg::ProviderRegistry> Snapshot() const;
		// Increments on every registration that added a provider.
		uint64_t Revision() const;
		// Registers one provider (a host's own).
		Registered Register(slab::mg::ProviderRegistration registration);
		// Registers a library's providers, all or none: a library with errors, or one of whose names is taken, adds nothing.
		Registered Register(const ProviderLibrary& library);
		// Registers every provider of a registry (a host's built-ins: slab::mg::RegisterHostProviders), all or none.
		Registered Register(const slab::mg::ProviderRegistry& registry);
		// Calls `listener` after each registration that added names, on the registering thread, outside the set's lock. Returns
		// an id for Unlisten.
		uint64_t Listen(Listener listener);
		void Unlisten(uint64_t id);

	  private:
		Registered Add(std::vector<slab::mg::ProviderRegistration> registrations, std::vector<slab::mg::Diagnostic> diagnostics);
		mutable std::mutex m_mutex;
		std::shared_ptr<const slab::mg::ProviderRegistry> m_registry;
		uint64_t m_revision = 0;
		std::map<uint64_t, std::shared_ptr<const Listener>> m_listeners;
		uint64_t m_nextListener = 1;
	};

	// The module's registry: one per process, what every program a host compiles links against. Starts empty: a host adds its
	// own providers (slab::mg::RegisterHostProviders and the values it answers) before its libraries.
	ProviderSet& Providers();
	// Loads a library and registers it in Providers(). The host calls it with the paths a module's options name, before it
	// compiles programs (and in its preprocess, first).
	ProviderSet::Registered RegisterProviderLibrary(const std::filesystem::path& path, std::string_view shaderRoot);

	// Which of a host's compiles a registration invalidates: each compile noted with the names its link could not bind
	// (CompileResult::unboundNames). Keys are the host's (a material row, a program). Thread-safe.
	class ProviderDependents {
	  public:
		// Records (or replaces) a compile's unbound names; empty names forget the key.
		void Note(uint64_t key, std::vector<std::string> unboundNames);
		void Forget(uint64_t key);
		// The keys whose unbound names one of `registered` matches (exactly, or as a "prefix.*" pattern), in key order; they are
		// forgotten (their recompile notes them again).
		std::vector<uint64_t> TakeInvalidated(std::span<const std::string> registered);
		size_t Size() const;

	  private:
		mutable std::mutex m_mutex;
		std::map<uint64_t, std::vector<std::string>> m_unbound;
	};

} // namespace materials
