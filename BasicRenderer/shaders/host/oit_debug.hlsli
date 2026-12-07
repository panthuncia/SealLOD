#ifndef HOST_OIT_DEBUG_HLSLI
#define HOST_OIT_DEBUG_HLSLI

// The transparency module's host debug interface (oit.debug.v1): where the module's debug views go. The module picks the
// active view (oit::DebugView, which the host posts each frame through oit::IFrameSource) and computes one normalized value
// per pixel; the host stores it in its own debug target, in its own format, and displays it. The module's integration pass
// calls it and declares the debug target, OitIn::DebugTarget, which the host binds to its own resource.
//
//   void OitHostWriteDebugValue(uint2 pixel, float value)   the active view's value at a full resolution pixel, in [0, 1]
//
// BasicRenderer's implementation is include/oit/brOitDebug.hlsli.

#include "include/oit/brOitDebug.hlsli"

#endif // HOST_OIT_DEBUG_HLSLI
