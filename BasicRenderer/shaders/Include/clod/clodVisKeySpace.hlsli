#ifndef CLOD_VIS_KEY_SPACE_HLSLI
#define CLOD_VIS_KEY_SPACE_HLSLI

// The visibility key's cluster field is split into CLod's own ids (clusters, then Reyes patches) below
// CLOD_VIS_KEY_EXTERNAL_BASE, and ranges that hosts hand to other producers above it. The C++ side is
// include/BasicRenderer/Extensions/VirtualGeometry/CLodVisKeySpace.h; keep the values equal.
static const uint CLOD_VIS_KEY_EXTERNAL_BASE = 0x02000000u;

bool ClodVisKeyIsExternal(uint clusterId)
{
    return clusterId >= CLOD_VIS_KEY_EXTERNAL_BASE;
}

#endif // CLOD_VIS_KEY_SPACE_HLSLI
