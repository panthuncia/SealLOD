#ifndef MATERIALS_MATERIAL_TEXTURES_HLSLI
#define MATERIALS_MATERIAL_TEXTURES_HLSLI

// materials.textures.v1: the host's material textures. The module's material evaluation samples every material texture
// through it; the host owns texture residency, streaming and descriptor resolve (Materials_Module_Plan.md MM3).
//
// A material texture is named by its descriptor (what the material row holds) and a streaming id (0: not streamed). The
// host implements (MaterialsHost/materials_textures.hlsli):
//
//   MaterialsHostTextureFeedback           what sampling accumulates for the host's selected-mip debug view; the module
//                                          carries it and reads it only through the two functions below
//   MaterialsHostTextureFeedback MaterialsHostMakeTextureFeedback(uint selectedMip, uint selectedMaxMip)
//   void MaterialsHostReadTextureFeedback(MaterialsHostTextureFeedback f, out uint selectedMip, out uint selectedMaxMip)
//                                          the feedback as the two debug values MaterialInputs carries
//   void MaterialsHostInitTextureFeedback(out MaterialsHostTextureFeedback f)   no mip selected yet
//   float4 MaterialsHostSampleGrad(Texture2D<float4> t, SamplerState s, uint streamingId, float2 uv, float2 ddx, float2 ddy,
//       inout MaterialsHostTextureFeedback f)   a material sample: the resident image, the mip it wanted recorded
//   float  MaterialsHostSampleGrad(Texture2D<float> t, ...)   the same for a one-channel texture
//   float4/float MaterialsHostSampleGrad(t, s, streamingId, uv, ddx, ddy)   with no feedback to accumulate
//   void MaterialsHostRecordTriplanarAccess(Texture2D<float4> or Texture2D<float> t, uint streamingId,
//       float2 xDdx, float2 xDdy, float2 yDdx, float2 yDdy, float2 zDdx, float2 zDdy, inout MaterialsHostTextureFeedback f)
//                                          a triplanar sample's three footprints, which the module then samples itself
//   uint MaterialsHostStreamedImage(uint streamingId)   the descriptor of the image streaming published for the texture;
//                                          0xffffffff while it has none (or streamingId is 0)
//   uint MaterialsHostResolveTextureDescriptor(uint descriptor, uint streamingId)   the streamed image, else descriptor
//   uint MaterialsHostResolveEvalTextureDescriptor(uint slot, uint descriptor, uint streamingId)   the same inside material
//                                          evaluation, where the host may have resolved the material's textures ahead
//                                          (slot: a MATERIAL_RESOLVED_TEXTURE_* constant)
//   bool MaterialsHostEnterMaterialFeedback()   opens a material evaluation's feedback scope; true for the outermost,
//                                          which then reports its footprint
//   void MaterialsHostRecordMaterialFootprint(uint feedbackSlot, float footprintLog2)   the finest footprint (log2 of the UV
//                                          one pixel covers) the evaluation saw; samples inside the scope record nothing
//   void MaterialsHostLeaveMaterialFeedback()   closes the scope
//   bool MaterialsHostSamplesFeedStreaming()   whether this invocation's samples feed streaming at all (a path tracer past
//                                          its primary hit: false); samples taken only for streaming's sake are skipped
//
// A host without streaming samples the descriptor, returns 0xffffffff for every streamed image and records nothing.

#include "MaterialsHost/materials_textures.hlsli"

#endif // MATERIALS_MATERIAL_TEXTURES_HLSLI
