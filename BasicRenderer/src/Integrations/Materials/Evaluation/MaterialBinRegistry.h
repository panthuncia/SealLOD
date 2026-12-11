#pragma once

#include <cstdint>
#include <unordered_map>
#include <vector>

#include <BasicRenderer/Pipeline/MaterialBinKeys.h>

// The material evaluation bins (docs/material/Materials_Cutover.md stage 14f; MaterialBinKeys.h): a slot per bin key.
// - Terrain's keys have fixed slots (kMaterialBinTerrain, kMaterialBinTerrainReyes), which the classification names directly. A
//   terrain bin is active, so evaluated, from its first acquisition on.
// - Program bins take the next slot, or one a retired program gave back (Reclaim).
// Slots below kMaterialFirstProgramBin are the host bins; the fallbacks among them are never active.
class MaterialBinRegistry {
public:
    struct AcquireResult {
        unsigned int slot = 0;
        bool createdSlot = false;
    };

    AcquireResult Acquire(br::render::MaterialBinKey key, unsigned int count = 1u)
    {
        if (count == 0u) {
            return {};
        }

        unsigned int slot = 0;
        bool createdSlot = false;
        const auto existing = m_slotMapping.find(key);
        if (existing != m_slotMapping.end()) {
            slot = existing->second;
        } else {
            createdSlot = true;
            if (const unsigned int fixed = FixedSlot(key); fixed != 0u) {
                slot = fixed;
            } else if (!m_reclaimedSlots.empty()) {
                slot = m_reclaimedSlots.back();
                m_reclaimedSlots.pop_back();
            } else {
                slot = m_nextSlot++;
                m_usageCounts.push_back(0u);
            }
            m_slotMapping.emplace(key, slot);
            m_activeSlots.push_back(slot);
            m_activeKeys.push_back(key);
        }
        m_usageCounts[slot] += count;
        return { slot, createdSlot };
    }

    // Drops references; the slot stays mapped (and terrain's active) until Reclaim.
    bool Release(br::render::MaterialBinKey key, unsigned int count = 1u)
    {
        if (count == 0u) {
            return false;
        }
        const auto existing = m_slotMapping.find(key);
        if (existing == m_slotMapping.end()) {
            return false;
        }
        const unsigned int slot = existing->second;
        if (slot >= m_usageCounts.size() || m_usageCounts[slot] < count) {
            return false;
        }
        m_usageCounts[slot] -= count;
        return true;
    }

    // Program bins only: unmaps an unused program bin's slot, so a later program bin can take it. Pixels reach a program bin only
    // through the program binding table. The caller proves the retirement: the table reclaims a bin only after it has had no
    // binding for its grace period (hundreds of commits, far more than the frames in flight), so no published or recording
    // frame still classifies a pixel into it.
    bool Reclaim(br::render::MaterialBinKey key)
    {
        if (!br::render::IsMaterialProgramBinKey(key)) {
            return false;
        }
        const auto existing = m_slotMapping.find(key);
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
            m_activeKeys.erase(m_activeKeys.begin() + static_cast<std::ptrdiff_t>(i));
            break;
        }
        m_reclaimedSlots.push_back(slot);
        return true;
    }

    unsigned int GetReclaimedSlotCount() const { return static_cast<unsigned int>(m_reclaimedSlots.size()); }

    bool TryGet(br::render::MaterialBinKey key, unsigned int& slot) const
    {
        const auto existing = m_slotMapping.find(key);
        if (existing == m_slotMapping.end()) {
            return false;
        }
        slot = existing->second;
        return true;
    }

    unsigned int GetUsageCount(br::render::MaterialBinKey key) const
    {
        unsigned int slot = 0;
        return TryGet(key, slot) && slot < m_usageCounts.size() ? m_usageCounts[slot] : 0u;
    }

    // Every slot below this is a bin (the histogram's size).
    unsigned int GetSlotsUsed() const { return m_nextSlot; }
    const std::vector<unsigned int>& GetActiveSlots() const { return m_activeSlots; }
    const std::vector<br::render::MaterialBinKey>& GetActiveKeys() const { return m_activeKeys; }

private:
    static unsigned int FixedSlot(br::render::MaterialBinKey key)
    {
        if (key == br::render::kMaterialTerrainKey) return br::render::kMaterialBinTerrain;
        if (key == br::render::kMaterialTerrainReyesKey) return br::render::kMaterialBinTerrainReyes;
        return 0u;
    }

    std::unordered_map<br::render::MaterialBinKey, unsigned int> m_slotMapping;
    std::vector<unsigned int> m_reclaimedSlots; // program bin slots given back, for the next program bin
    unsigned int m_nextSlot = br::render::kMaterialFirstProgramBin;
    std::vector<unsigned int> m_usageCounts = std::vector<unsigned int>(br::render::kMaterialFirstProgramBin, 0u);
    std::vector<unsigned int> m_activeSlots;
    std::vector<br::render::MaterialBinKey> m_activeKeys;
};
