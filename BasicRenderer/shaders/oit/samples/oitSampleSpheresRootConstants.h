#ifndef OIT_SAMPLE_SPHERES_ROOT_CONSTANTS_H
#define OIT_SAMPLE_SPHERES_ROOT_CONSTANTS_H

// The transparency sample provider's root constants (OitSampleSpheresPass). Floats are bit-cast (asfloat).
#define OIT_SAMPLE_SPHERES_CONFIG_DESCRIPTOR_INDEX UintRootConstant0
#define OIT_SAMPLE_SPHERES_CENTER_X UintRootConstant1
#define OIT_SAMPLE_SPHERES_CENTER_Y UintRootConstant2
#define OIT_SAMPLE_SPHERES_CENTER_Z UintRootConstant3
#define OIT_SAMPLE_SPHERES_RING_RADIUS UintRootConstant4
#define OIT_SAMPLE_SPHERES_SPHERE_RADIUS UintRootConstant5
#define OIT_SAMPLE_SPHERES_COUNT UintRootConstant6
#define OIT_SAMPLE_SPHERES_ALPHA UintRootConstant7
// 1: the raster is AVBOIT's low resolution one (occupancy, capture); 0: full resolution (shade).
#define OIT_SAMPLE_SPHERES_LOW_RESOLUTION UintRootConstant8

#endif // OIT_SAMPLE_SPHERES_ROOT_CONSTANTS_H
