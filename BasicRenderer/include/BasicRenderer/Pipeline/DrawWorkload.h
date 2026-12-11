#pragma once

#include <BasicRenderer/Pipeline/RenderPhase.h>

#include <cstddef>
#include <cstdint>
#include <functional>

// What draws a mesh in a render phase (docs/material/Materials_Cutover.md stage 14f): blended or alpha-tested, the phase, and
// the CLod and skinned-shadow splits. Material evaluation is not part of it: programs and terrain evaluate in bins
// (MaterialBinKeys.h), not per draw workload.
struct DrawWorkloadKey {
    bool alphaBlend = false;
    bool alphaTest = false;
    RenderPhase renderPhase;
    bool clodOnly = false;
    bool skinnedShadowCaster = false;

    // alphaBlend and alphaTest packed, as recipes store them (StaticSceneRecipe.cpp) and diagnostics print them.
    uint32_t BlendBits() const noexcept { return (alphaBlend ? 1u : 0u) | (alphaTest ? 2u : 0u); }
    void SetBlendBits(uint32_t bits) noexcept {
        alphaBlend = (bits & 1u) != 0u;
        alphaTest = (bits & 2u) != 0u;
    }

    bool operator==(const DrawWorkloadKey& other) const noexcept {
        return alphaBlend == other.alphaBlend
            && alphaTest == other.alphaTest
            && renderPhase == other.renderPhase
            && clodOnly == other.clodOnly
            && skinnedShadowCaster == other.skinnedShadowCaster;
    }

    struct Hasher {
        size_t operator()(const DrawWorkloadKey& key) const noexcept {
            size_t seed = std::hash<uint32_t>()(key.BlendBits());
            seed ^= RenderPhase::Hasher{}(key.renderPhase) + 0x9e3779b9 + (seed << 6) + (seed >> 2);
            seed ^= std::hash<bool>()(key.clodOnly) + 0x9e3779b9 + (seed << 6) + (seed >> 2);
            seed ^= std::hash<bool>()(key.skinnedShadowCaster) + 0x9e3779b9 + (seed << 6) + (seed >> 2);
            return seed;
        }
    };
};
