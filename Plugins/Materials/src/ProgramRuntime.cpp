#include "Materials/ProgramRuntime.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>

#include "Materials/MaterialDynamicRecord.h"

namespace materials {

	uint32_t ProgramRuntime::Find(std::string_view key) const {
		const auto found = m_byKey.find(std::string(key));
		return found == m_byKey.end() ? kNoProgram : found->second;
	}

	uint32_t ProgramRuntime::Add(ProgramSource source) {
		if (!source.program || !source.source.ok) throw std::invalid_argument("a runtime program needs a compiled program and its source");
		if (!source.program->fitted || source.program->fits.empty()) throw std::invalid_argument("a runtime program needs its fit plans");
		const uint32_t index = static_cast<uint32_t>(m_programs.size());
		RuntimeProgram entry;
		entry.key = source.source.fileName;
		entry.name = source.material + " (" + entry.key + ")";
		const auto &program = *source.program;
		entry.recordWords = program.surface.maySimple ? 0u : (program.fits.front().recordBytes + 3u) / 4u;
		entry.closures = program.fits.front().plan.after.closures;
		entry.dynamicLayout = program.Constants(slab::mg::ConstantClass::PerFrameDynamic);
		entry.instanceLayout = program.Constants(slab::mg::ConstantClass::PerInstance);
		entry.feedback = source.source.feedback;
		entry.source = std::move(source);
		m_byKey.emplace(entry.key, index);
		m_programs.push_back(std::move(entry));
		return index;
	}

	std::vector<uint32_t> ProgramRuntime::Tick(std::span<const uint32_t> keep) {
		for (auto it = m_freeing.begin(); it != m_freeing.end();) {
			if (++it->commits <= m_config.instanceGraceCommits) {
				++it;
				continue;
			}
			Free(it->row);
			it = m_freeing.erase(it);
		}
		std::vector<uint32_t> retired;
		for (uint32_t index = 0; index < m_programs.size(); ++index) {
			RuntimeProgram &program = m_programs[index];
			if (program.retired) continue;
			if (program.instances != 0u || std::ranges::find(keep, index) != keep.end()) {
				program.idleCommits = 0;
				continue;
			}
			if (++program.idleCommits < m_config.retireIdleCommits) continue;
			program.retired = true;
			m_byKey.erase(program.key);
			retired.push_back(index);
		}
		return retired;
	}

	uint32_t ProgramRuntime::AddInstance(uint32_t program, const slab::mg::Instance &instance, std::span<const std::string> streams,
										 const ResolveProgramTexture &resolve) {
		RuntimeProgram &entry = m_programs.at(program);
		const uint32_t row = m_instances.Add(program, *entry.source.program, instance, entry.source.source, streams, resolve, false);
		if (row >= m_uses.size()) m_uses.resize(row + 1u, 0u);
		++entry.instances;
		entry.idleCommits = 0;
		return row;
	}

	void ProgramRuntime::ReplaceInstance(uint32_t row, uint32_t program, const slab::mg::Instance &instance, std::span<const std::string> streams,
										 const ResolveProgramTexture &resolve) {
		const RuntimeProgram &entry = m_programs.at(program);
		m_instances.Replace(row, *entry.source.program, instance, entry.source.source, streams, resolve, false);
	}

	void ProgramRuntime::Retain(uint32_t row) { ++m_uses.at(row); }

	void ProgramRuntime::Release(uint32_t row) {
		if (row >= m_uses.size() || m_uses[row] == 0u) throw std::logic_error("an instance row released more often than retained");
		if (--m_uses[row] != 0u) return;
		if (m_config.instanceGraceCommits == 0u) {
			Free(row);
		} else {
			m_freeing.push_back({ row, 0u });
		}
	}

	void ProgramRuntime::Free(uint32_t row) {
		// Retained again during its grace: kept.
		if (m_uses[row] != 0u) return;
		const uint32_t program = m_instances.Rows()[row].program;
		m_instances.Remove(row);
		if (program < m_programs.size() && m_programs[program].instances != 0u) --m_programs[program].instances;
		std::erase_if(m_dynamicValues, [row](const auto &entry) { return entry.first == row; });
	}

	void ProgramRuntime::SetDynamicValues(std::vector<std::pair<uint32_t, Values>> values) { m_dynamicValues = std::move(values); }

	void ProgramRuntime::SetObjectValue(uint64_t objectId, const std::string &slot, std::optional<std::array<float, 4>> value) {
		if (value) {
			m_objectValues[objectId][slot] = *value;
		} else if (auto it = m_objectValues.find(objectId); it != m_objectValues.end()) {
			it->second.erase(slot);
			if (it->second.empty()) m_objectValues.erase(it);
		}
	}

	namespace {
		// The record of `layout` holding those of `values` it has a slot for; empty when it has none of them. Integer and boolean
		// slots take the first component.
		std::vector<std::array<uint32_t, 4>> PackValues(const slab::mg::ConstantLayout &layout, const ProgramRuntime::Values &values) {
			std::vector<std::optional<slab::mg::Value>> slots(layout.slots.size());
			bool any = false;
			for (size_t s = 0; s < layout.slots.size(); ++s) {
				const auto value = values.find(layout.slots[s].name);
				if (value == values.end()) continue;
				const std::array<float, 4> &v = value->second;
				slab::mg::Value encoded = slab::mg::Value::Of(layout.slots[s].type);
				for (size_t k = 0; k < 4; ++k) encoded.f[k] = v[k];
				encoded.i = static_cast<int32_t>(v[0]);
				encoded.b = v[0] != 0.0f;
				slots[s] = std::move(encoded);
				any = true;
			}
			if (!any) return {};
			return PackDynamicRecord(layout, slots);
		}
	} // namespace

	void ProgramRuntime::BuildValueRecords(ProgramStorage &out) const {
		// Both kinds of record share one pool and are rebuilt whole: records are small and change only when a controller sets a
		// value. A dynamic record per instance with values, in its program's per-frame layout; a per-instance record per object
		// with values and program with any of those slots, found through the (object, program) table.
		const uint32_t instanceRows = static_cast<uint32_t>(m_instances.Rows().size());
		out.dynamicOffsets.assign(std::max<uint32_t>(instanceRows, 64u), UINT32_MAX);
		out.dynamic.assign(1u, ProgramStorage::Row16{});
		const auto append = [&](const std::vector<std::array<uint32_t, 4>> &record) {
			const uint32_t first = static_cast<uint32_t>(out.dynamic.size());
			out.dynamic.insert(out.dynamic.end(), record.begin(), record.end());
			return first;
		};
		for (const auto &[row, values] : m_dynamicValues) {
			if (row >= instanceRows || out.dynamicOffsets[row] != UINT32_MAX) continue;
			const uint32_t program = m_instances.Rows()[row].program;
			if (program >= m_programs.size()) continue;
			const auto record = PackValues(m_programs[program].dynamicLayout, values);
			if (!record.empty()) out.dynamicOffsets[row] = append(record);
		}
		std::vector<InstanceRecordKey> keys;
		for (const auto &[objectId, values] : m_objectValues) {
			for (uint32_t program = 0; program < m_programs.size(); ++program) {
				const RuntimeProgram &entry = m_programs[program];
				if (entry.retired || entry.instanceLayout.slots.empty()) continue;
				const auto record = PackValues(entry.instanceLayout, values);
				if (!record.empty()) keys.push_back({ objectId, program, append(record) });
			}
		}
		out.instanceRecords = BuildInstanceRecordTable(keys);
	}

	void ProgramRuntime::BuildStorage(ProgramStorage &out) const {
		out.rows = m_instances.Rows();
		const auto &constants = m_instances.Constants();
		out.constants.resize(constants.size() / 16u);
		if (!out.constants.empty()) std::memcpy(out.constants.data(), constants.data(), out.constants.size() * sizeof(ProgramStorage::Row16));
		out.spans = m_instances.Spans();
		BuildValueRecords(out);
	}

} // namespace materials
