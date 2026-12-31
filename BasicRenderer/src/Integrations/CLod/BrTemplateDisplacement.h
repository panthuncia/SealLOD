#pragma once

#include <cstddef>
#include <algorithm>
#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include <ORGClusterLOD/Runtime/CLodSceneLayouts.h>

// The displacement bound of every mesh template row (CLodMeshTemplate::displacementBound), kept up to date as its material changes.
// A template names a material record (a mesh's, a material override's, or the one behind a hierarchy root's palette), the record a
// material row, and the program table gives each row's bound (BrMaterialProgramTable::TakeDisplacementBounds). A change to any of the
// three returns the template rows to write again: whole ones, since the published tables are written by the row. No locks: MeshManager's.
namespace br::render {

	class BrTemplateDisplacement {
	public:
		using Row = org::clod::CLodMeshTemplate;
		using ChangedRows = std::vector<std::pair<uint32_t, Row>>; // template index and its row

		// The material record the template's bound comes from (clodDrawMesh.hlsli CLodTemplateDisplacementMaterial).
		static uint32_t RecordOf(const Row& row) { return row.materialSlotBase + (row.materialSlotCount > 1u ? row.materialSlotCount : 0u); }

		// The bound a template with this row has now.
		float BoundOf(const Row& row) const {
			const uint32_t record = RecordOf(row);
			return record < m_records.size() ? RowBound(m_records[record].materialRow) : 0.0f;
		}

		// The template's row is (about to be) written: gives it its bound and follows its record from now on.
		// `skinSlots`: the skinning slots that pose the template, when they are more than the row's.
		void SetTemplate(uint32_t index, Row& row, std::vector<uint32_t> skinSlots = {}) {
			if (skinSlots.empty()) skinSlots.push_back(row.skinningInstanceSlot);
			row.displacementBound = BoundOf(row);
			if (index >= m_templates.size()) m_templates.resize(size_t{ index } + 1u);
			Template& entry = m_templates[index];
			const uint32_t record = RecordOf(row);
			if (!entry.used || entry.record != record) {
				RemoveTemplate(index);
				if (record >= m_records.size()) m_records.resize(size_t{ record } + 1u);
				entry.used = true;
				entry.record = record;
				entry.place = static_cast<uint32_t>(m_records[record].templates.size());
				m_records[record].templates.push_back(index);
			}
			if (entry.skinSlots != skinSlots) NoteSkinBounds(index, entry.skinSlots, 0.0f);
			entry.row = row;
			entry.skinSlots = std::move(skinSlots);
			NoteSkinBounds(index, entry.skinSlots, row.displacementBound);
		}

		void RemoveTemplate(uint32_t index) {
			if (index >= m_templates.size() || !m_templates[index].used) return;
			Template& entry = m_templates[index];
			std::vector<uint32_t>& templates = m_records[entry.record].templates;
			templates[entry.place] = templates.back();
			m_templates[templates[entry.place]].place = entry.place;
			templates.pop_back();
			entry.used = false;
			NoteSkinBounds(index, entry.skinSlots, 0.0f);
		}

		float TemplateBound(uint32_t index) const {
			return index < m_templates.size() && m_templates[index].used ? m_templates[index].row.displacementBound : 0.0f;
		}

		// By skinning slot, the largest bound of the templates that use it; null when none has one. Another list when a value changes.
		std::shared_ptr<const std::vector<float>> SkinBounds() const {
			if (!m_skinBoundsChanged) return m_skinBounds;
			m_skinBoundsChanged = false;
			std::vector<float> bounds;
			for (const auto& [key, bound] : m_skinnedTemplates) {
				if (key.first >= bounds.size()) bounds.resize(size_t{ key.first } + 1u);
				bounds[key.first] = (std::max)(bounds[key.first], bound);
			}
			if (bounds.empty()) m_skinBounds = nullptr;
			else if (!m_skinBounds || *m_skinBounds != bounds) m_skinBounds = std::make_shared<const std::vector<float>>(std::move(bounds));
			return m_skinBounds;
		}

		// A material record names a material row. A record that is freed keeps its row until it is written again.
		void SetRecord(uint32_t record, uint32_t materialRow, ChangedRows& changed) {
			if (record >= m_records.size()) m_records.resize(size_t{ record } + 1u);
			Record& entry = m_records[record];
			if (entry.materialRow == materialRow) return;
			if (entry.materialRow != kNone) {
				std::vector<uint32_t>& records = m_rowRecords[entry.materialRow];
				records[entry.place] = records.back();
				m_records[records[entry.place]].place = entry.place;
				records.pop_back();
			}
			entry.materialRow = materialRow;
			if (materialRow == kNone) return Refresh(record, changed);
			if (materialRow >= m_rowRecords.size()) m_rowRecords.resize(size_t{ materialRow } + 1u);
			entry.place = static_cast<uint32_t>(m_rowRecords[materialRow].size());
			m_rowRecords[materialRow].push_back(record);
			Refresh(record, changed);
		}

		// The bound of every material row that displaces; the others have none.
		void SetMaterialBounds(std::span<const std::pair<uint32_t, float>> bounds, ChangedRows& changed) {
			const std::unordered_map<uint32_t, float> before = std::exchange(m_bounds, { bounds.begin(), bounds.end() });
			const auto refresh = [&](uint32_t materialRow) {
				if (materialRow >= m_rowRecords.size()) return;
				for (const uint32_t record : m_rowRecords[materialRow]) Refresh(record, changed);
			};
			for (const auto& [row, bound] : before) {
				if (!m_bounds.contains(row)) refresh(row);
			}
			for (const auto& [row, bound] : m_bounds) {
				if (const auto old = before.find(row); old == before.end() || old->second != bound) refresh(row);
			}
		}

	private:
		static constexpr uint32_t kNone = 0xFFFFFFFFu;
		struct Template {
			Row row{};
			std::vector<uint32_t> skinSlots;
			uint32_t record = 0;
			uint32_t place = 0; // in the record's templates
			bool used = false;
		};
		struct Record {
			uint32_t materialRow = kNone;
			uint32_t place = 0; // in the row's records
			std::vector<uint32_t> templates;
		};

		float RowBound(uint32_t materialRow) const {
			const auto found = m_bounds.find(materialRow);
			return found != m_bounds.end() ? found->second : 0.0f;
		}

		void NoteSkinBounds(uint32_t index, const std::vector<uint32_t>& skinSlots, float bound) {
			for (const uint32_t skinSlot : skinSlots) NoteSkinBound(index, skinSlot, bound);
		}

		void NoteSkinBound(uint32_t index, uint32_t skinSlot, float bound) {
			if (skinSlot == kNone) return;
			const std::pair key{ skinSlot, index };
			const auto found = m_skinnedTemplates.find(key);
			if (found == m_skinnedTemplates.end() ? bound == 0.0f : found->second == bound) return;
			if (bound == 0.0f) m_skinnedTemplates.erase(found);
			else m_skinnedTemplates.insert_or_assign(key, bound);
			m_skinBoundsChanged = true;
		}

		void Refresh(uint32_t record, ChangedRows& changed) {
			const float bound = RowBound(m_records[record].materialRow);
			for (const uint32_t index : m_records[record].templates) {
				Row& row = m_templates[index].row;
				if (row.displacementBound == bound) continue;
				row.displacementBound = bound;
				NoteSkinBounds(index, m_templates[index].skinSlots, bound);
				changed.emplace_back(index, row);
			}
		}

		std::vector<Template> m_templates;               // by template index
		std::vector<Record> m_records;                   // by material record
		std::vector<std::vector<uint32_t>> m_rowRecords; // by material row
		std::unordered_map<uint32_t, float> m_bounds;    // by material row
		std::map<std::pair<uint32_t, uint32_t>, float> m_skinnedTemplates; // the displaced ones, by skinning slot and template index
		mutable std::shared_ptr<const std::vector<float>> m_skinBounds;    // SkinBounds
		mutable bool m_skinBoundsChanged = false;
	};

} // namespace br::render
