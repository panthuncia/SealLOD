#include "rootConstantEncoding.h"

#ifndef __TRANSMISSION_BACKGROUND_ROOT_CONSTANTS_H__
#define __TRANSMISSION_BACKGROUND_ROOT_CONSTANTS_H__

// The transmission background (D160; TransmissionBackgroundPass.h, Lighting/transmissionBackground.hlsl): the opaque HDR image and
// linear depth after deferred shading, with a mip chain, which raster's forward bucket refracts through (clodHostShade.hlsli).
#define TRANSMISSION_BACKGROUND_SOURCE_SRV UintRootConstant2  // the downsample's source mip (the copy reads the HDR target and depth)
#define TRANSMISSION_BACKGROUND_TARGET0_UAV UintRootConstant3 // the first written mip (the copy: mip 0)
#define TRANSMISSION_BACKGROUND_TARGET1_UAV UintRootConstant5 // the downsample's next four mips, ~0u past the chain
#define TRANSMISSION_BACKGROUND_TARGET2_UAV UintRootConstant6
#define TRANSMISSION_BACKGROUND_TARGET3_UAV UintRootConstant9
#define TRANSMISSION_BACKGROUND_TARGET4_UAV UintRootConstant10
#define TRANSMISSION_BACKGROUND_SOURCE_SIZE UintRootConstant20 // the source's width (low 16 bits) and height (high 16 bits)

// The chain's mips: mip 0 at the render resolution, then a downsample of five mips and another of five.
#define TRANSMISSION_BACKGROUND_MIPS 11u

#endif // __TRANSMISSION_BACKGROUND_ROOT_CONSTANTS_H__
