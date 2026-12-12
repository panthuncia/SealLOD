#ifndef BR_OLD_PATH_COUNTERS_HLSLI
#define BR_OLD_PATH_COUNTERS_HLSLI

// Fixed-path work per consumer (docs/material/Materials_Cutover.md stage 14a): each fixed branch that still shades counts its
// fragments or hits into Builtin::MaterialPrograms::OldPathCounters, which the program table reads back and logs
// (BrMaterialPrograms.cpp TakeOldPathCounters, the words in this order). The bins' pixels come from the classification's counts
// instead. The counters go with the fixed path (stages 14b-14d). A pass that counts declares the buffer as UAV.

#define BR_OLD_PATH_FORWARD 0u
#define BR_OLD_PATH_DEEP_VISIBILITY 1u
#define BR_OLD_PATH_RAY_HIT 2u
#define BR_OLD_PATH_RAY_HIT_TERRAIN 3u
#define BR_OLD_PATH_PATH_HIT 4u
#define BR_OLD_PATH_PATH_HIT_TERRAIN 5u

// One atomic per wave: the lanes that reach the call.
void BrCountOldPath(uint consumer)
{
    const uint lanes = WaveActiveCountBits(true);
    if (WaveIsFirstLane())
    {
        RWStructuredBuffer<uint> counters = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::MaterialPrograms::OldPathCounters)];
        InterlockedAdd(counters[consumer], lanes);
    }
}

#endif // BR_OLD_PATH_COUNTERS_HLSLI
