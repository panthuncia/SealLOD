#include "rootConstantEncoding.h"

#ifndef __RAY_TRACED_SUBSURFACE_ROOT_CONSTANTS_H__
#define __RAY_TRACED_SUBSURFACE_ROOT_CONSTANTS_H__

// The ray traced subsurface passes (OP10.7; RayTracedSubsurfacePass.h, Lighting/rayTracedSubsurface.hlsl). Slots 0, 1 and 13 are
// CLod's (CLOD_RT_SEC_TLAS_SRV, CLOD_RT_SEC_CLAS_INFO_SRV, CLOD_RT_SEC_INSTANCE_ROWS_SRV), which the ray queries read.
#define RT_SUBSURFACE_SIGNAL_UAV UintRootConstant2     // the frame's demodulated estimate (rgb), a = 1 on subsurface pixels
#define RT_SUBSURFACE_MODULATION_UAV UintRootConstant3 // what the estimate was divided by (rgb)
#define RT_SUBSURFACE_RESERVOIR0_UAV UintRootConstant5 // the reservoirs, two frames: the frame index's parity writes
#define RT_SUBSURFACE_RESERVOIR1_UAV UintRootConstant6
#define RT_SUBSURFACE_HISTORY0_UAV UintRootConstant7   // the accumulated estimate, two frames, the same way
#define RT_SUBSURFACE_HISTORY1_UAV UintRootConstant8
#define RT_SUBSURFACE_FLAGS UintRootConstant9          // RT_SUBSURFACE_FLAG_*
#define RT_SUBSURFACE_TRACED UintRootConstant10        // 1 when the scene had a TLAS this frame (else the trace writes nothing lit)
#define RT_SUBSURFACE_LIST_BASE UintRootConstant20     // the first entry of the Slab pixel list this dispatch takes, ~0u: the grid
#define RT_SUBSURFACE_LIST_SRV UintRootConstant21      // Builtin::SlabTiles::PixelList's descriptor (declared only with the lists)

#define RT_SUBSURFACE_FLAG_REUSE 0x1u      // ReSTIR on the refraction direction (BR_RT_SUBSURFACE_REUSE=0 clears it)
#define RT_SUBSURFACE_FLAG_ACCUMULATE 0x2u // temporal accumulation of the demodulated estimate (BR_RT_SUBSURFACE_DENOISE=0 clears it)
#define RT_SUBSURFACE_FLAG_DEBUG 0x4u      // the resolve shows red: history length, green: entry re-hit missed (BR_RT_SUBSURFACE_DEBUG=1)

#endif // __RAY_TRACED_SUBSURFACE_ROOT_CONSTANTS_H__
