#include "Materials/MaterialInstanceData.h"

#include <algorithm>
#include <stdexcept>
#include <string>

namespace materials {

	uint32_t StreamPresence(const slab::mg::GeneratedProgram &program, std::span<const std::string> meshStreams) {
		uint32_t bits = 0;
		for (size_t k = 0; k < program.streams.size() && k < 24; ++k) {
			if (std::find(meshStreams.begin(), meshStreams.end(), program.streams[k]) != meshStreams.end()) {
				bits |= 1u << k;
			}
		}
		return bits;
	}

	uint32_t MaterialInstancePool::Add(uint32_t programSlot, const slab::mg::Program &program, const slab::mg::Instance &instance,
									   const slab::mg::GeneratedProgram &source, std::span<const std::string> meshStreams, const ResolveProgramTexture &resolve,
									   bool proxy) {
		if (instance.program != program.hash || source.program != program.hash) {
			throw std::invalid_argument("MaterialInstancePool::Add: the instance or the source is not of program " + program.hash.Hex());
		}
		if (instance.block.size() != program.Constants().size || instance.bindings.size() != program.roles.size()) {
			throw std::invalid_argument("MaterialInstancePool::Add: the instance does not match the program's layout");
		}
		const uint64_t layout = (uint64_t(instance.block.size()) << 32u) | instance.bindings.size();
		if (const auto freed = m_freeByLayout.find(layout); freed != m_freeByLayout.end() && !freed->second.empty()) {
			const uint32_t reused = freed->second.back();
			freed->second.pop_back();
			m_free[reused] = 0;
			m_rows[reused].program = programSlot;
			Replace(reused, program, instance, source, meshStreams, resolve, proxy);
			return reused;
		}
		MaterialInstanceRow row;
		m_blockSizes.push_back(static_cast<uint32_t>(instance.block.size()));
		m_roleCounts.push_back(static_cast<uint32_t>(instance.bindings.size()));
		row.program = programSlot;
		row.constantOffset = static_cast<uint32_t>(m_constants.size());
		m_constants.insert(m_constants.end(), instance.block.begin(), instance.block.end());
		m_constants.resize((m_constants.size() + 15) & ~size_t(15), 0);
		row.spanOffset = static_cast<uint32_t>(m_spans.size());
		for (uint32_t r = 0; r < instance.bindings.size(); ++r) {
			const ProgramTextureBinding t = resolve ? resolve(r, instance.bindings[r]) : ProgramTextureBinding{};
			MaterialBindingSpanEntry e;
			e.descriptorIndex = t.descriptorIndex;
			e.samplerIndex = t.samplerIndex;
			e.streamingTextureID = t.streamingTextureID;
			e.packedRole = PackProgramSpanRole(r, instance.bindings[r]) | (t.srgbView ? kSpanSrgbView : 0u);
			m_spans.push_back(e);
		}
		row.flags = (StreamPresence(source, meshStreams) & kInstanceRowStreamMask) | (proxy ? kInstanceRowProxy : 0u);
		m_rows.push_back(row);
		m_free.push_back(0);
		return static_cast<uint32_t>(m_rows.size() - 1);
	}

	uint32_t MaterialInstancePool::Copy(uint32_t rowIndex, uint32_t programSlot) {
		if (rowIndex >= m_rows.size() || m_free[rowIndex] != 0) {
			throw std::invalid_argument("MaterialInstancePool::Copy: row " + std::to_string(rowIndex) + " is not in use");
		}
		const uint32_t blockSize = m_blockSizes[rowIndex];
		const uint32_t roleCount = m_roleCounts[rowIndex];
		uint32_t target = 0;
		if (const auto freed = m_freeByLayout.find((uint64_t(blockSize) << 32u) | roleCount); freed != m_freeByLayout.end() && !freed->second.empty()) {
			target = freed->second.back();
			freed->second.pop_back();
			m_free[target] = 0;
		} else {
			MaterialInstanceRow row;
			row.constantOffset = static_cast<uint32_t>(m_constants.size());
			m_constants.resize(m_constants.size() + ((size_t{blockSize} + 15) & ~size_t(15)), 0);
			row.spanOffset = static_cast<uint32_t>(m_spans.size());
			m_spans.resize(m_spans.size() + roleCount);
			m_blockSizes.push_back(blockSize);
			m_roleCounts.push_back(roleCount);
			m_rows.push_back(row);
			m_free.push_back(0);
			target = static_cast<uint32_t>(m_rows.size() - 1);
		}
		const MaterialInstanceRow source = m_rows[rowIndex];
		MaterialInstanceRow &row = m_rows[target];
		std::copy_n(m_constants.begin() + source.constantOffset, blockSize, m_constants.begin() + row.constantOffset);
		std::copy_n(m_spans.begin() + source.spanOffset, roleCount, m_spans.begin() + row.spanOffset);
		row.program = programSlot;
		row.flags = source.flags;
		return target;
	}

	void MaterialInstancePool::Remove(uint32_t rowIndex) {
		if (rowIndex >= m_rows.size() || m_free[rowIndex] != 0) {
			throw std::invalid_argument("MaterialInstancePool::Remove: row " + std::to_string(rowIndex) + " is not in use");
		}
		m_free[rowIndex] = 1;
		m_freeByLayout[(uint64_t(m_blockSizes[rowIndex]) << 32u) | m_roleCounts[rowIndex]].push_back(rowIndex);
	}

	size_t MaterialInstancePool::FreeRows() const {
		size_t count = 0;
		for (const auto &[layout, rows] : m_freeByLayout) count += rows.size();
		return count;
	}

	void MaterialInstancePool::Replace(uint32_t rowIndex, const slab::mg::Program &program, const slab::mg::Instance &instance,
									   const slab::mg::GeneratedProgram &source, std::span<const std::string> meshStreams, const ResolveProgramTexture &resolve,
									   bool proxy) {
		if (instance.program != program.hash || source.program != program.hash) {
			throw std::invalid_argument("MaterialInstancePool::Replace: the instance or the source is not of program " + program.hash.Hex());
		}
		if (rowIndex >= m_rows.size() || instance.block.size() != m_blockSizes[rowIndex] || instance.bindings.size() != m_roleCounts[rowIndex] ||
			instance.block.size() != program.Constants().size || instance.bindings.size() != program.roles.size()) {
			throw std::invalid_argument("MaterialInstancePool::Replace: the row does not have the instance's layout");
		}
		MaterialInstanceRow &row = m_rows[rowIndex];
		std::copy(instance.block.begin(), instance.block.end(), m_constants.begin() + row.constantOffset);
		for (uint32_t r = 0; r < instance.bindings.size(); ++r) {
			const ProgramTextureBinding t = resolve ? resolve(r, instance.bindings[r]) : ProgramTextureBinding{};
			MaterialBindingSpanEntry &e = m_spans[row.spanOffset + r];
			e.descriptorIndex = t.descriptorIndex;
			e.samplerIndex = t.samplerIndex;
			e.streamingTextureID = t.streamingTextureID;
			e.packedRole = PackProgramSpanRole(r, instance.bindings[r]) | (t.srgbView ? kSpanSrgbView : 0u);
		}
		row.flags = (StreamPresence(source, meshStreams) & kInstanceRowStreamMask) | (proxy ? kInstanceRowProxy : 0u);
	}

} // namespace materials
