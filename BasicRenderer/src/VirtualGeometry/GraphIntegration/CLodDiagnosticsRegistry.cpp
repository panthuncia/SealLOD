#include "VirtualGeometry/GraphIntegration/CLodDiagnosticsRegistry.h"

#include <algorithm>
#include <unordered_set>
#include <utility>

namespace clod {

	namespace {

		bool SameResource(const std::weak_ptr<org::Resource>& a, const std::shared_ptr<org::Resource>& b) {
			return !a.owner_before(b) && !b.owner_before(a);
		}

		uint32_t VariantBit(CLodDiagnosticVariant variant) {
			return 1u << static_cast<uint32_t>(variant);
		}

	} // namespace

	CLodDiagnosticsRegistry& CLodDiagnosticsRegistry::Instance() {
		static CLodDiagnosticsRegistry registry;
		return registry;
	}

	CLodDiagnosticsRegistry::Entry* CLodDiagnosticsRegistry::FindEntryLocked(const std::shared_ptr<org::Resource>& resource) {
		for (auto& entry : m_entries) {
			if (SameResource(entry.resource, resource)) {
				return &entry;
			}
		}
		return nullptr;
	}

	void CLodDiagnosticsRegistry::UnpublishLocked(const std::shared_ptr<org::Resource>& resource) {
		if (auto* entry = FindEntryLocked(resource)) {
			entry->published = false;
		}
	}

	void CLodDiagnosticsRegistry::ApplyLocked(const CLodDiagnosticRecord& record) {
		if (!record.resource) {
			return;
		}
		if (record.kind == CLodDiagnosticRecord::Kind::Unpublish) {
			UnpublishLocked(record.resource);
			return;
		}
		auto* entry = FindEntryLocked(record.resource);
		if (!entry) {
			entry = &m_entries.emplace_back();
			entry->resource = record.resource;
		}
		entry->published = true;
		if (record.visibleClusterCapacity) {
			entry->visibleClusterCapacity = record.visibleClusterCapacity;
		}
		entry->buffers |= record.buffers;
		entry->variants |= VariantBit(record.variant);
	}

	void CLodDiagnosticsRegistry::PruneLocked() {
		std::erase_if(m_entries, [](const Entry& entry) { return entry.resource.expired(); });
	}

	void CLodDiagnosticsRegistry::Apply(const CLodDiagnosticRecord& record) {
		std::scoped_lock lock(m_mutex);
		PruneLocked();
		ApplyLocked(record);
	}

	void CLodDiagnosticsRegistry::Commit(std::span<const CLodDiagnosticRecord> records, const std::function<bool(uint32_t scope)>& scopeRebuilt) {
		std::scoped_lock lock(m_mutex);
		PruneLocked();
		// The directory's resources are the build's extension instances', which are new every build. A listing of a scope the build
		// rebuilt that it does not list again belongs to a graph that is retiring: it leaves the directory now, so first-match
		// lookups never see the old graph's buffers. Listings of scopes the build did not rebuild stay: their graphs keep running.
		std::unordered_set<std::string> republished;
		for (const auto& record : records) {
			if (record.kind == CLodDiagnosticRecord::Kind::Publish && !record.key.empty()) {
				republished.insert(record.key);
			}
		}
		for (auto it = m_listings.begin(); it != m_listings.end();) {
			if (republished.contains(it->first) || !(scopeRebuilt && scopeRebuilt(it->second.scope))) {
				++it;
				continue;
			}
			if (auto previous = it->second.resource.lock()) {
				UnpublishLocked(previous);
			}
			it = m_listings.erase(it);
		}
		for (const auto& record : records) {
			if (!record.resource) {
				continue;
			}
			if (record.kind == CLodDiagnosticRecord::Kind::Publish && !record.key.empty()) {
				// A resource replaced under the same name leaves the directory, so first-match lookups see the new one.
				auto& listing = m_listings[record.key];
				if (auto previous = listing.resource.lock(); previous && previous != record.resource) {
					UnpublishLocked(previous);
				}
				listing.resource = record.resource;
				listing.scope = record.scope;
			}
			ApplyLocked(record);
		}
	}

	std::shared_ptr<org::Resource> CLodDiagnosticsRegistry::Find(CLodDiagnosticVariant variant, CLodDiagnosticBuffer buffer) const {
		const uint32_t bufferBit = CLodDiagnosticBufferBit(buffer);
		const uint32_t variantBit = VariantBit(variant);
		std::scoped_lock lock(m_mutex);
		for (const auto& entry : m_entries) {
			if (!entry.published || !(entry.buffers & bufferBit) || !(entry.variants & variantBit)) {
				continue;
			}
			if (auto resource = entry.resource.lock()) {
				return resource;
			}
		}
		return {};
	}

	uint32_t CLodDiagnosticsRegistry::FindVisibleClusterCapacity(CLodDiagnosticVariant variant) const {
		const uint32_t bufferBit = CLodDiagnosticBufferBit(CLodDiagnosticBuffer::VisibleClusters);
		const uint32_t variantBit = VariantBit(variant);
		uint32_t capacity = 0u;
		std::scoped_lock lock(m_mutex);
		for (const auto& entry : m_entries) {
			if (entry.visibleClusterCapacity && (entry.buffers & bufferBit) && (entry.variants & variantBit) && !entry.resource.expired()) {
				capacity = *entry.visibleClusterCapacity;
			}
		}
		return capacity;
	}

	void CLodDiagnosticsRegistry::Reset() {
		std::scoped_lock lock(m_mutex);
		m_entries.clear();
		m_listings.clear();
	}

	void RecordCLodDiagnostic(CLodBuildContext* context, CLodDiagnosticRecord record) {
		if (context) {
			context->RecordDiagnostic(std::move(record));
			return;
		}
		CLodDiagnosticsRegistry::Instance().Apply(record);
	}

	void CommitCLodDiagnostics(std::span<const CLodDiagnosticRecord> records, const std::function<bool(uint32_t scope)>& scopeRebuilt) {
		CLodDiagnosticsRegistry::Instance().Commit(records, scopeRebuilt);
	}

	void ResetCLodDiagnostics() {
		CLodDiagnosticsRegistry::Instance().Reset();
	}

} // namespace clod
