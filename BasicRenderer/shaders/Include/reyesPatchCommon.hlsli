#ifndef __REYES_PATCH_COMMON_HLSLI__
#define __REYES_PATCH_COMMON_HLSLI__

// What BasicRenderer's Reyes displacement (include/materials/clodHostDisplacement.hlsli, behind the CLod displacement interface)
// builds on: CLod's patch geometry and camera-derivative helpers (CLodShaders/include/clodReyesPatch*.hlsli), included in the
// order their text always had. Every displaced row displaces through its material program (clodProgramDisplacement.hlsli); the
// fixed terrain displacement went in OP7.3, the object height atlas, triplanar height and material height maps in stage 14d.

#include "include/dynamicSwizzle.hlsli"
#include "include/materialTextureBinding.hlsli"
#include "include/clodReyesTransition.hlsli"
#include "CLodShaders/include/clodScene.hlsli"

#include "CLodShaders/include/clodReyesPatch.hlsli"

#include "CLodShaders/include/clodReyesPatchCamera.hlsli"

#include "CLodShaders/include/clodReyesPatchScreenDerivatives.hlsli"

#endif // __REYES_PATCH_COMMON_HLSLI__
