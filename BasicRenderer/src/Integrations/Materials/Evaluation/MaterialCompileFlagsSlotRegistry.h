#pragma once

#include <algorithm>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "BasicRenderer/Assets/TechniqueDescriptor.h"

class MaterialCompileFlagsSlotRegistry {
public:
    struct AcquireResult {
        unsigned int slot = 0;
        bool createdSlot = false;
        bool becameActive = false;
    };

    AcquireResult Acquire(MaterialCompileFlags flags, unsigned int count = 1u)
    {
        if (count == 0u) {
            return {};
        }

        unsigned int slot = 0;
        bool createdSlot = false;
        const auto existing = m_slotMapping.find(flags);
        if (existing != m_slotMapping.end()) {
            slot = existing->second;
        } else if (IsProgramBinKey(flags) && !m_reclaimedSlots.empty()) {
            // A program bin takes a slot another program bin gave back (Reclaim).
            createdSlot = true;
            slot = m_reclaimedSlots.back();
            m_reclaimedSlots.pop_back();
            m_slotMapping.emplace(flags, slot);
            m_activeSlots.push_back(slot);
            m_activeFlags.push_back(flags);
        } else {
            createdSlot = true;
            slot = m_nextSlot++;
            ++m_slotsUsed;
            m_usageCounts.push_back(0u);
            m_slotMapping.emplace(flags, slot);
            // Compile-flag slots are written into GPU-visible mesh records and
            // therefore have interned, lifetime-stable meaning. A released CPU
            // owner does not prove that every published or in-flight record has
            // stopped referring to the slot.
            m_activeSlots.push_back(slot);
            m_activeFlags.push_back(flags);
        }

        const bool becameActive = createdSlot;
        m_usageCounts[slot] += count;
        return { slot, createdSlot, becameActive };
    }

    bool Release(MaterialCompileFlags flags, unsigned int count = 1u)
    {
        if (count == 0u) {
            return false;
        }
        const auto existing = m_slotMapping.find(flags);
        if (existing == m_slotMapping.end()) {
            return false;
        }

        const unsigned int slot = existing->second;
        if (slot >= m_usageCounts.size() || m_usageCounts[slot] < count) {
            return false;
        }

        m_usageCounts[slot] -= count;
        // Preserve the mapping and evaluation dispatch for the renderer
        // lifetime. Reclamation requires a publication/fence retirement proof,
        // which this ownership counter intentionally does not provide.
        return true;
    }

    // Program bins only (key bit 63; BrMaterialPrograms.h): unmaps an unused program bin's slot, so a later program bin can take
    // it. Mesh records never name a program bin's slot: pixels reach it only through the program binding table. The caller
    // proves the retirement: the table reclaims a bin only after it has had no binding for its grace period (hundreds of
    // commits, far more than the frames in flight), so no published or recording frame still classifies a pixel into it.
    // Other keys keep their slots for the renderer's lifetime (Release above).
    bool Reclaim(MaterialCompileFlags flags)
    {
        if (!IsProgramBinKey(flags)) {
            return false;
        }
        const auto existing = m_slotMapping.find(flags);
        if (existing == m_slotMapping.end()) {
            return false;
        }
        const unsigned int slot = existing->second;
        if (slot >= m_usageCounts.size() || m_usageCounts[slot] != 0u) {
            return false;
        }
        m_slotMapping.erase(existing);
        for (std::size_t i = 0; i < m_activeSlots.size(); ++i) {
            if (m_activeSlots[i] != slot) continue;
            m_activeSlots.erase(m_activeSlots.begin() + static_cast<std::ptrdiff_t>(i));
            m_activeFlags.erase(m_activeFlags.begin() + static_cast<std::ptrdiff_t>(i));
            break;
        }
        m_reclaimedSlots.push_back(slot);
        return true;
    }

    unsigned int GetReclaimedSlotCount() const { return static_cast<unsigned int>(m_reclaimedSlots.size()); }

    bool TryGet(MaterialCompileFlags flags, unsigned int& slot) const
    {
        const auto existing = m_slotMapping.find(flags);
        if (existing == m_slotMapping.end()) {
            return false;
        }
        slot = existing->second;
        return true;
    }

    unsigned int GetUsageCount(MaterialCompileFlags flags) const
    {
        unsigned int slot = 0;
        return TryGet(flags, slot) && slot < m_usageCounts.size() ? m_usageCounts[slot] : 0u;
    }

    unsigned int GetSlotsUsed() const { return m_slotsUsed; }
    const std::vector<unsigned int>& GetActiveSlots() const { return m_activeSlots; }
    const std::vector<MaterialCompileFlags>& GetActiveFlags() const { return m_activeFlags; }

private:
    static bool IsProgramBinKey(MaterialCompileFlags flags) { return (static_cast<uint64_t>(flags) >> 63u) != 0u; }

    std::unordered_map<MaterialCompileFlags, unsigned int> m_slotMapping;
    std::vector<unsigned int> m_reclaimedSlots; // program bin slots given back, for the next program bin
    unsigned int m_nextSlot = 1u;
    unsigned int m_slotsUsed = 1u;
    std::vector<unsigned int> m_usageCounts = { 0u };
    std::vector<unsigned int> m_activeSlots;
    std::vector<MaterialCompileFlags> m_activeFlags;
};
