#include "Integrations/Materials/Programs/BrMeshStreams.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <mutex>
#include <set>
#include <utility>

#include <spdlog/spdlog.h>

#include <ORGMaterials/Graph/MaterialHlsl.h>

namespace br::render {

	namespace {

		using Entries = std::vector<std::pair<uint32_t, uint32_t>>; // (name id, set index), in set order

		struct Template {
			Entries named;
			std::vector<uint32_t> materialRows;
			uint64_t meshId = 0;
		};

		struct RowStreams {
			std::vector<std::string> names; // the named attribute sets among the program's streams
		};

		struct Registry {
			std::mutex mutex;
			std::map<uint32_t, Template> templates;
			std::map<uint32_t, RowStreams> rows; // material rows whose program reads a named stream
			std::map<uint32_t, uint32_t> wanted; // name id -> material rows reading it
			std::set<std::pair<uint32_t, uint64_t>> reported;
			uint64_t revision = 0;
		};

		Registry& Streams() {
			static Registry registry;
			return registry;
		}

		bool DigitsFrom(const std::string& name, size_t first) {
			if (first >= name.size()) return false;
			return std::all_of(name.begin() + static_cast<std::ptrdiff_t>(first), name.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; });
		}

		bool AnyWanted(const Registry& registry, const Entries& entries) {
			return std::any_of(entries.begin(), entries.end(), [&](const auto& entry) { return registry.wanted.contains(entry.first); });
		}

		// Reports the streams `row` reads that template `t` lacks, once per (row, mesh).
		void Check(Registry& registry, uint32_t row, const Template& t) {
			const auto streams = registry.rows.find(row);
			if (streams == registry.rows.end()) return;
			std::string missing;
			for (const std::string& name : streams->second.names) {
				const uint32_t id = org::materials::graph::HlslInputId(name);
				if (std::none_of(t.named.begin(), t.named.end(), [&](const auto& entry) { return entry.first == id; }))
					missing += (missing.empty() ? "" : ", ") + name;
			}
			if (missing.empty() || !registry.reported.emplace(row, t.meshId).second) return;
			spdlog::warn("Material programs: material row {} reads geometry stream(s) {} that mesh {} does not have: their defaults apply", row, missing,
				t.meshId);
		}

	} // namespace

	bool BrIsNamedAttributeSet(const std::string& name) {
		if (name.empty() || name == "color0") return false;
		if (name.rfind("TEXCOORD_", 0) == 0 && DigitsFrom(name, 9u)) return false;
		if ((name.rfind("UV", 0) == 0 || name.rfind("uv", 0) == 0) && DigitsFrom(name, 2u)) return false;
		return true;
	}

	void SetBrMeshStreams(uint32_t meshTemplateIndex, std::span<const std::string> setNames, std::span<const uint32_t> materialRows, uint64_t meshId) {
		Template next;
		for (uint32_t set = 0; set < setNames.size(); ++set) {
			if (BrIsNamedAttributeSet(setNames[set])) next.named.emplace_back(org::materials::graph::HlslInputId(setNames[set]), set);
		}
		next.materialRows.assign(materialRows.begin(), materialRows.end());
		next.meshId = meshId;
		Registry& registry = Streams();
		std::scoped_lock lock(registry.mutex);
		Template& slot = registry.templates[meshTemplateIndex];
		const bool changes = AnyWanted(registry, slot.named) || AnyWanted(registry, next.named);
		slot = std::move(next);
		if (changes) ++registry.revision;
		if (!registry.rows.empty()) {
			for (const uint32_t row : slot.materialRows) Check(registry, row, slot);
		}
	}

	void RemoveBrMeshStreams(uint32_t meshTemplateIndex) {
		Registry& registry = Streams();
		std::scoped_lock lock(registry.mutex);
		const auto found = registry.templates.find(meshTemplateIndex);
		if (found == registry.templates.end()) return;
		if (AnyWanted(registry, found->second.named)) ++registry.revision;
		registry.templates.erase(found);
	}

	void SetBrMaterialRowStreams(uint32_t materialRow, std::span<const std::string> streams) {
		RowStreams next;
		for (const std::string& stream : streams) {
			if (BrIsNamedAttributeSet(stream)) next.names.push_back(stream);
		}
		Registry& registry = Streams();
		std::scoped_lock lock(registry.mutex);
		const auto found = registry.rows.find(materialRow);
		if (found != registry.rows.end() && found->second.names == next.names) return;
		// The wanted names: a name joins with its first row and leaves with its last.
		const auto adjust = [&](const std::vector<std::string>& names, int delta) {
			for (const std::string& name : names) {
				const uint32_t id = org::materials::graph::HlslInputId(name);
				uint32_t& count = registry.wanted[id];
				if (delta > 0) {
					if (count++ == 0u) ++registry.revision;
				} else if (count > 0u && --count == 0u) {
					registry.wanted.erase(id);
					++registry.revision;
				}
			}
		};
		if (found != registry.rows.end()) {
			adjust(found->second.names, -1);
			registry.rows.erase(found);
		}
		if (next.names.empty()) return;
		adjust(next.names, +1);
		registry.rows.emplace(materialRow, std::move(next));
		for (const auto& [index, t] : registry.templates) {
			if (std::find(t.materialRows.begin(), t.materialRows.end(), materialRow) != t.materialRows.end()) Check(registry, materialRow, t);
		}
	}

	uint64_t BrMeshStreamsRevision() {
		Registry& registry = Streams();
		std::scoped_lock lock(registry.mutex);
		return registry.revision;
	}

	std::vector<uint32_t> BrMeshStreamWords() {
		Registry& registry = Streams();
		std::scoped_lock lock(registry.mutex);
		std::vector<uint32_t> words(1u, 0u);
		if (registry.wanted.empty()) return words;
		uint32_t rows = 0;
		for (const auto& [row, t] : registry.templates) {
			if (AnyWanted(registry, t.named)) rows = row + 1u;
		}
		words.assign(1u + rows, 0u);
		words[0] = rows;
		for (const auto& [row, t] : registry.templates) {
			if (row >= rows || !AnyWanted(registry, t.named)) continue;
			words[1u + row] = static_cast<uint32_t>(words.size());
			const size_t countWord = words.size();
			words.push_back(0u);
			for (const auto& [id, set] : t.named) {
				if (!registry.wanted.contains(id)) continue;
				words.push_back(id);
				words.push_back(set);
				++words[countWord];
			}
		}
		return words;
	}

	uint64_t BrMeshStreamsMissingPairs() {
		Registry& registry = Streams();
		std::scoped_lock lock(registry.mutex);
		return registry.reported.size();
	}

} // namespace br::render
