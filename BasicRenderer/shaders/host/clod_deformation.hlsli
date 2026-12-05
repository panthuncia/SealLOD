#ifndef HOST_CLOD_DEFORMATION_HLSLI
#define HOST_CLOD_DEFORMATION_HLSLI

// The CLod host deformation interface. The host maps a draw record's skinning slot to the slot CLod reads bones from:
//   uint ClodHostResolveSkinningSlot(uint drawRecordIndex, uint sourceSlot);
//   uint ClodHostResolveAssemblySkinningSlot(uint drawRecordIndex, uint sourceSlot, uint assemblyTransformIndex);
// Both return sourceSlot when the host does not redirect it, and 0xFFFFFFFF when the redirected slot is not ready.

#include "include/clodHostDeformation.hlsli"

#endif // HOST_CLOD_DEFORMATION_HLSLI
