#ifndef __CONSTANTS_HLSLI__
#define __CONSTANTS_HLSLI__

#define PI 3.1415926538

#define MIN_PERCEPTUAL_ROUGHNESS 0.06  // <- used to default to 0.45 but various artifacts can be seen up to 0.08 in fp32 too; 0.06 is a good tradeoff
#define MIN_ROUGHNESS (MIN_PERCEPTUAL_ROUGHNESS*MIN_PERCEPTUAL_ROUGHNESS)

#define MIN_N_DOT_V 1e-4

#define MEDIUMP_FLT_MAX    65504.0
#define saturateMediump(x) min(x, MEDIUMP_FLT_MAX)


#endif //__CONSTANTS_HLSLI__