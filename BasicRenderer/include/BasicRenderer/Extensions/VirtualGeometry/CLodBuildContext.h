#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "BasicRenderer/Extensions/VirtualGeometry/CLodDiagnostics.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodInstances.h"

namespace org { class Buffer; class Resource; }

// CLod's own types the context carries; CLod's runtime defines them (src/VirtualGeometry/GraphIntegration/CLodCoreExports.h,
// src/VirtualGeometry/Streaming/CLodStreamingGraphBinding.h). A host only passes them along.
class CLodCoreExports;
struct CLodStreamingGraphBinding;

// What CLod's extensions of one graph build share with each other and with the host: one context per build, across the graphs
// of its epochs. The host makes it before the build, hands it to every CLod extension it makes for the build
// (CLodExtensionOptions::buildContext, the streaming tail's constructor), fills its inputs when the build starts (Begin) and reads
// what CLod left in it when the build is published (primary, Streaming, TakeDiagnostics).
namespace clod {

	// The opaque (visibility buffer) variant's buffers that the host's material evaluation reads. The variant fills these in its
	// PrepareForBuild, which runs before the host's pass declarations.
	struct CLodPrimaryBuffers {
		std::shared_ptr<org::Buffer> visibleClusters;
		std::shared_ptr<org::Buffer> visibleClusterCounter;
		std::shared_ptr<org::Buffer> visibleClusterTransformIndices;
		uint32_t visibleClusterCapacity = 0;
		// Null unless Reyes tessellation is on for the variant.
		std::shared_ptr<org::Buffer> reyesDiceQueue;
		std::shared_ptr<org::Buffer> reyesTessTableConfigs;
		std::shared_ptr<org::Buffer> reyesTessTableVertices;
		std::shared_ptr<org::Buffer> reyesTessTableTriangles;
	};

	// One change to CLod's diagnostics directory (CLodDiagnostics.h: the buffers diagnostics look up by variant and name). Made
	// during a build and kept in its context until the host commits them (CommitCLodDiagnostics); made outside one, applied at
	// once.
	struct CLodDiagnosticRecord {
		enum class Kind : uint8_t {
			Publish,    // lists the resource under its variant and buffers
			Unpublish,  // takes it out of the lookups (its variant, buffers and capacity stay with it)
		};
		Kind kind = Kind::Publish;
		std::shared_ptr<org::Resource> resource;
		CLodDiagnosticVariant variant = CLodDiagnosticVariant::VisibilityBuffer;
		// The CLodDiagnosticBuffer names it is listed under, one bit each (1u << buffer). May be 0: listed, under no name.
		uint32_t buffers = 0;
		// The visible cluster buffer's capacity (FindCLodVisibleClusterCapacity), when the publication carries one.
		std::optional<uint32_t> visibleClusterCapacity;
		// Publish: the name the resource is listed under. Another resource listed under the same name leaves the directory when
		// this one is committed.
		std::string key;
		// The host's scope the record was made in (CLodBuildContext::Inputs::diagnosticScope). A commit drops the entries of the
		// scopes it rebuilt that it does not list again.
		uint32_t scope = 0;
	};

	constexpr uint32_t CLodDiagnosticBufferBit(CLodDiagnosticBuffer buffer) noexcept { return 1u << static_cast<uint32_t>(buffer); }

	class CLodBuildContext {
	public:
		// What the host tells CLod about the build, at its start.
		struct Inputs {
			// Whether the build declares the epoch of CLod's core extension (BasicRenderer: Visibility). Without it, the build's
			// other CLod extensions work with the attached graphs' streaming binding.
			bool declaresCore = false;
			// The epoch filter (org::RenderGraph::PassEpochFilter) of the graph the core extension is built into, and the value of
			// a graph with no epoch filter.
			uint32_t coreGraphEpoch = 0;
			uint32_t untaggedGraphEpoch = UINT32_MAX;
			// The streaming binding of the attached graphs, which a build that does not declare the core's epoch takes.
			std::shared_ptr<CLodStreamingGraphBinding> attachedStreaming;
			// Whether the build makes the shadow variant: its streaming lists are per build, so the build makes new streaming
			// buffers instead of sharing the attached ones.
			bool buildHasShadowVariant = false;
			// The instances that moved this frame, for virtual shadow page invalidation. Null: the shadow variant asks the host's
			// default.
			std::shared_ptr<const ICLodInstanceChanges> movedShadowCasters;
			// The scope a diagnostics record made now on this thread belongs to (BasicRenderer: the host epoch of the declaration
			// epoch current on the thread). Unset: scope 0.
			std::function<uint32_t()> diagnosticScope;
		};

		// Host: the build starts on this thread. Records made from now until End are kept for the commit.
		void Begin(Inputs inputs);
		// Host: the build's graphs are built. Records made after this are applied at once, and StreamingBinding returns null.
		void End();
		bool InBuild() const;
		// Set by Begin; read during the build.
		const Inputs& GetInputs() const noexcept { return m_inputs; }

		// The core extension's buffers that the host's material evaluation reads (the core fills them in its PrepareForBuild).
		CLodPrimaryBuffers primary;
		// What the core extension exports to the other CLod extensions, made in the core's PrepareForBuild, which runs before
		// theirs. Null without a core extension in the build.
		std::shared_ptr<CLodCoreExports> core;

		// The build's streaming binding, made by the first CLod extension that asks (the attached one when the build does not
		// declare the core's epoch). Null outside the build. Any thread.
		CLodStreamingGraphBinding* StreamingBinding();
		// The binding this build made, or null: what the host attaches to its streaming service when it publishes the build.
		std::shared_ptr<CLodStreamingGraphBinding> Streaming() const;

		// A change to the diagnostics directory: kept until the host takes it during the build, applied at once outside it.
		// Any thread.
		void RecordDiagnostic(CLodDiagnosticRecord record);
		// Host: the records the build made, in the order they were made, for CommitCLodDiagnostics.
		std::vector<CLodDiagnosticRecord> TakeDiagnostics();

	private:
		mutable std::mutex m_mutex;
		Inputs m_inputs;
		bool m_inBuild = false;
		std::shared_ptr<CLodStreamingGraphBinding> m_streaming;
		std::vector<CLodDiagnosticRecord> m_diagnostics;
	};

	// Host, at a build's publication: makes the build's records (TakeDiagnostics) current in CLod's diagnostics directory, in
	// order. A record's key replaces the resource listed under it before. An entry of a scope for which scopeRebuilt is true and
	// that the records do not list again leaves the directory: it belonged to a graph that is retiring.
	void CommitCLodDiagnostics(std::span<const CLodDiagnosticRecord> records, const std::function<bool(uint32_t scope)>& scopeRebuilt);
	// Host: empties CLod's diagnostics directory (when the renderer that published into it is torn down).
	void ResetCLodDiagnostics();

} // namespace clod
