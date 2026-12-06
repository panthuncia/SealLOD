// The virtual shadow map library's wave helpers: lane arithmetic over a 128-bit wave mask (WaveActiveBallot).
#ifndef VSM_WAVE_HLSLI
#define VSM_WAVE_HLSLI

uint VsmCountBits128(uint4 m)
{
    return countbits(m.x) + countbits(m.y) + countbits(m.z) + countbits(m.w);
}

// The number of lanes in mask before laneIndex.
uint VsmLaneRankInGroup(uint4 mask, uint laneIndex)
{
    uint word = laneIndex >> 5; // / 32
    uint bit = laneIndex & 31; // % 32

    uint4 prefixMask = uint4(0, 0, 0, 0);

    // Lanes in earlier 32-bit words: keep whole mask
    [unroll]
    for (uint i = 0; i < 4; ++i)
    {
        if (i < word)
        {
            prefixMask[i] = mask[i];
        }
        else if (i == word)
        {
            // Only keep bits below our bit in this word
            uint lowerBitsMask = (bit == 0) ? 0u : ((1u << bit) - 1u);
            prefixMask[i] = mask[i] & lowerBitsMask;
        }
        else
        {
            prefixMask[i] = 0;
        }
    }

    return VsmCountBits128(prefixMask);
}

// The lowest lane set in m (some lane must be).
uint VsmFirstLaneFromMask(uint4 m)
{
    int b = firstbitlow(m.x);
    if (b >= 0)
        return (uint) b;

    b = firstbitlow(m.y);
    if (b >= 0)
        return 32u + (uint) b;

    b = firstbitlow(m.z);
    if (b >= 0)
        return 64u + (uint) b;

    b = firstbitlow(m.w);
    return 96u + (uint) b;
}

#endif // VSM_WAVE_HLSLI
