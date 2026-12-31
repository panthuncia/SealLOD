#ifndef HOST_CLOD_MATERIAL_HLSLI
#define HOST_CLOD_MATERIAL_HLSLI

// The CLod host material interface: CLod includes these paths, and the host supplies what is behind them. CLod hands the host
// an opaque material slot and a geometry feature mask (clod/clodMaterialSlot.hlsli) and never reads what a slot names.
// BasicRenderer's implementations live with its materials code (include/materials/clodHost*.hlsli).
//
// This file, for binning and cluster setup:
//   uint ClodHostMaterialBin(uint materialSlot, uint featureMask)    the material evaluation bin a visibility pixel lists under
//   uint ClodHostRasterBucket(uint materialSlot, uint featureMask)   the raster bucket a cluster sorts into (its PSO)
//   uint ClodHostRasterMaterial(uint materialSlot)                   the opaque raster material CLod carries to raster time
//   uint ClodHostMaterialRoutes(uint materialSlot)                   CLOD_ROUTE_*: where the slot's clusters go. The host keeps the union of
//                                                                    a palette's slots in the record behind it (CLodTemplateRoutes)
// plus the host's own accessors (BR: ClodHostMaterialDataIndex, for its material evaluation).
//
// The raster-time interface takes the raster material, in three files so a shader pulls in only the dependencies it uses:
//
// CLodHost/clod_material_raster.hlsli: hardware and software raster, culling.
//   uint ClodHostRasterFlags(uint rasterMaterial)                     CLOD_RASTER_FLAG_* (the per-slot raster flag table)
//   uint ClodHostCoverageUvSet(uint rasterMaterial)                   the UV set every alpha test of the material takes its uv from
//   bool ClodHostHasMeaningfulDisplacement(uint rasterMaterial)       Reyes candidates; ray tracing leaves these to raster
//   void ClodHostRasterCoverage(CLodRasterSample sample)              pixel shaders: discards the pixel the coverage rejects (pixel
//                                                                     derivatives). The sample (CLod's clodRasterSample.hlsli) holds the
//                                                                     coverage UV set and what the bucket's defines ask for
//                                                                     (CLOD_HOST_RASTER_SAMPLE_REQUIREMENTS: position, instance, colour, normal, UV sets)
//   ClodHostAlphaMaterial ClodHostLoadAlphaMaterial(uint rasterMaterial)                       software raster, once per cluster
//   bool ClodHostAlphaTestFailed(ClodHostAlphaMaterial m, CLodRasterSample sample)            software raster, per sample (the
//                                                                     same sample, with its gradients: gradients 1)
//
// CLodHost/clod_material_ray.hlsli: ray tracing any-hit, BVH build and micromap demand.
//   uint ClodHostCoverageUvSet(uint rasterMaterial)                   as in the raster file
//   uint ClodHostRaySampleRequirements(uint rasterMaterial)           the raster sample bits a hit fills for the material
//   bool ClodHostRayThrough(CLodRasterSample sample, float footprintUv, float facing, bool testMip, out bool translucent,
//       out CLodRtTranslucency translucency)                         sample.uv: ClodHostCoverageUvSet's; facing: the ray's cosine
//                                                                     to the triangle, above 0. An alpha-tested
//                                                                     material: whether its test lets the ray through. A
//                                                                     CLOD_RASTER_FLAG_RAY_TRANSLUCENT one: translucent, false,
//                                                                     and its opacity and what its covered share lets through
//                                                                     (per face; thick: absorption between faces)
//   bool ClodHostRayDoubleSided(uint rasterMaterial)                  rays that cull back faces see both faces of its triangles
//   uint ClodHostOmmIdentity(uint rasterMaterial)                     the micromaps baked for the material (0: none)
//   uint ClodHostRayHitGroupContribution(uint rasterMaterial)         what a ray tracing instance drawing the material adds to
//                                                                     a ray's hit group index (0: the pipeline's first groups)
//   void ClodHostRequestRayAlphaTestMips(uint rasterMaterial)         asks streaming for the mips ray alpha tests sample
//
// CLodHost/clod_material_displacement.hlsli: Reyes geometric displacement.
//   ClodHostDisplacementMaterial ClodHostLoadDisplacementMaterial(uint rasterMaterial)
//   bool ClodHostDisplacementEnabled(ClodHostDisplacementMaterial m)
//   float ClodHostDisplacementMagnitude(ClodHostDisplacementMaterial m)   bound on the object-space offset
//   uint ClodHostDisplacementUvSet(ClodHostDisplacementMaterial m)        the UV set the displacement samples, or CLOD_NO_UV_SET
//   void ClodHostDisplacePatchTriangle(m, ...)                            a patch micro-triangle's displaced corners
//
// The host also supplies the raster PSO defines: CLod keys its raster PSOs by the host's raster bucket flags, which the host
// turns into defines and into CLod's bucket traits (BasicRenderer/Pipeline/CLodRasterBucketTraits.h).

#include "include/materials/clodHostMaterial.hlsli"

#endif // HOST_CLOD_MATERIAL_HLSLI
