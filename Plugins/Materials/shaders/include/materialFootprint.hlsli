#ifndef MATERIALS_MATERIAL_FOOTPRINT_HLSLI
#define MATERIALS_MATERIAL_FOOTPRINT_HLSLI

// Footprint feedback (SlabCore MaterialFeedback.h; docs/material/Materials_Codegen.md §6.5): a program's evaluation reports,
// once per coordinate base, the log2 of the base's screen footprint. The client (the application's texture streaming) reads the
// buffer back or runs its own pass over it, and turns (instance row, base) with the program's feedback metadata into requests.
// Nothing here knows about streaming, residency or texture ids.
//
// The buffer (the host's, RWStructuredBuffer<uint>):
//   word  instanceRow * MATERIALS_FOOTPRINT_BASES + base
//   value (log2 + 32) * 256 as an integer, at least 1 (MaterialsEncodeFootprint); 0xFFFFFFFF: no report
// Each word keeps the finest (smallest) value written since the client last reset it to 0xFFFFFFFF; the client owns the reset.
// Writes are InterlockedMin, reduced over the wave first: one atomic per base per wave where the wave shares an instance.
//
// The host defines, for the kernel (materialKernel.hlsli; without it nothing is reported):
//   MATERIALS_HOST_FOOTPRINT_TARGET(input, buffer, instanceRow)   bool, with out uints: the buffer's descriptor heap index and
//       the input's instance row; false: this evaluation reports nothing (no buffer, or an evaluation that should not drive
//       the client, such as a path tracer's secondary hit)

#define MATERIALS_FOOTPRINT_BASES 4u // SlabCore kFeedbackMaxBases
#define MATERIALS_FOOTPRINT_NONE 3.0e38f
#define MATERIALS_FOOTPRINT_EMPTY_WORD 0xFFFFFFFFu

// A UV base: log2 of the larger of the two screen gradients' lengths.
float MaterialsFootprintLog2Uv(float4 ddx, float4 ddy)
{
    const float major = max(dot(ddx.xy, ddx.xy), dot(ddy.xy, ddy.xy));
    return 0.5f * log2(max(major, 1.0e-16f));
}

// A position base: the finest of its three axis planes (yz, zx, xy), so a planar or triplanar projection of it is never asked
// for coarser than it is sampled.
float MaterialsFootprintLog2Planes(float4 ddx, float4 ddy)
{
    const float x = max(dot(ddx.yz, ddx.yz), dot(ddy.yz, ddy.yz));
    const float y = max(dot(ddx.zx, ddx.zx), dot(ddy.zx, ddy.zx));
    const float z = max(dot(ddx.xy, ddx.xy), dot(ddy.xy, ddy.xy));
    return 0.5f * log2(max(min(x, min(y, z)), 1.0e-16f));
}

uint MaterialsEncodeFootprint(float footprintLog2)
{
    return max(1u, (uint)(max(footprintLog2 + 32.0f, 0.0f) * 256.0f));
}

// MaterialsRecordFootprint(buffer, word, footprintLog2), the write, is in materialKernel.hlsli: it reads the descriptor heap,
// which only a host that asks for feedback (MATERIALS_HOST_FOOTPRINT_TARGET) has.

#endif // MATERIALS_MATERIAL_FOOTPRINT_HLSLI
