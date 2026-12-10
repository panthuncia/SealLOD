#ifndef RAY_TRACED_REFLECTION_HIT_RECORD_HLSLI
#define RAY_TRACED_REFLECTION_HIT_RECORD_HLSLI

// A reflection ray's hit, one per pixel: rayTracedReflections.hlsl writes it, the hit classification
// (MaterialsHost/materials_classify.hlsli under MATERIALS_HOST_RAY_HITS), the programs' ray hit variants
// (materials_program_pixel.hlsli under PSO_CLOD_RAY_HIT) and the hit shades read it. 80 bytes (RayTracedReflectionsPass.h).

#define CLOD_RT_REFLECTION_NO_HIT 0xFFFFFFFFu

struct CLodRtReflectionHit
{
    uint4 packedCluster; // the hit's cluster as raster's culling would have recorded it (CLodRtPackHitCluster)
    uint drawRecord;     // CLOD_RT_REFLECTION_NO_HIT when the pixel has nothing to shade
    uint transformIndex; // CLodRtHit::transformIndex
    uint primitive;
    uint frontFace;
    float2 barycentrics;
    float t;
    float coneWidth;     // the footprint's width at the hit, in world units
    float3 origin;
    uint materialRow;    // the material table row at the hit (its palette resolved)
    float3 direction;
    float pad;
};

// The bin a hit lists under in the hit classification (Materials::Programs::RayHitBins: its row is live on a program whose ray
// hit variant is built); ~0: the fixed hit shade lights it.
uint CLodRtReflectionHitBin(CLodRtReflectionHit hit)
{
    StructuredBuffer<uint> bins = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::RayHitBins)];
    uint rows;
    uint stride;
    bins.GetDimensions(rows, stride);
    return hit.materialRow < rows ? bins[hit.materialRow] : 0xFFFFFFFFu;
}

#endif // RAY_TRACED_REFLECTION_HIT_RECORD_HLSLI
