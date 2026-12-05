#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "BasicRenderer/Extensions/VirtualGeometry/CLodBuildContext.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodDiagnostics.h"

namespace org { class Resource; }

namespace clod {

	// CLod's diagnostics directory: the resources CLod's extensions published for diagnostics, with the variant and the buffer
	// names each is listed under (CLodDiagnosticRecord). Process-wide, any thread. It replaces the renderer's ECS directory CLod
	// used before (Components::Resource with a buffer tag and the variant's type tag), with the same rules:
	// - an entry is one resource (by identity), and keeps its names, variants and capacity after it is unpublished, until the
	//   resource goes;
	// - a build's records are committed at its publication, where a key (the resource's name) replaces the resource listed under
	//   it before, and the entries of rebuilt scopes that the build does not list again leave the directory;
	// - lookups take the first live published entry, in the order entries were first made.
	class CLodDiagnosticsRegistry {
	public:
		static CLodDiagnosticsRegistry& Instance();

		// A record made outside a build: changes the entry only, never the keyed listings (as an ECS write outside a build did).
		void Apply(const CLodDiagnosticRecord& record);
		// A build's records, in order (CommitCLodDiagnostics).
		void Commit(std::span<const CLodDiagnosticRecord> records, const std::function<bool(uint32_t scope)>& scopeRebuilt);

		std::shared_ptr<org::Resource> Find(CLodDiagnosticVariant variant, CLodDiagnosticBuffer buffer) const;
		// The capacity carried by the variant's visible cluster buffer, published or not; the last entry's when there are several.
		uint32_t FindVisibleClusterCapacity(CLodDiagnosticVariant variant) const;

		void Reset();

	private:
		struct Entry {
			std::weak_ptr<org::Resource> resource;
			uint32_t buffers = 0;   // CLodDiagnosticBufferBit
			uint32_t variants = 0;  // 1u << CLodDiagnosticVariant
			std::optional<uint32_t> visibleClusterCapacity;
			bool published = false;
		};
		struct Listing {
			std::weak_ptr<org::Resource> resource;
			uint32_t scope = 0;
		};

		Entry* FindEntryLocked(const std::shared_ptr<org::Resource>& resource);
		void ApplyLocked(const CLodDiagnosticRecord& record);
		void UnpublishLocked(const std::shared_ptr<org::Resource>& resource);
		// Drops the entries of resources that are gone (their ECS entities went with them).
		void PruneLocked();

		mutable std::mutex m_mutex;
		std::vector<Entry> m_entries;
		std::unordered_map<std::string, Listing> m_listings;
	};

	// Records into the build's context, or applies at once without one.
	void RecordCLodDiagnostic(CLodBuildContext* context, CLodDiagnosticRecord record);

} // namespace clod
