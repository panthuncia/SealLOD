#include "Materials/MaterialInstanceData.h"

#include <algorithm>
#include <stdexcept>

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
		return static_cast<uint32_t>(m_rows.size() - 1);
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
