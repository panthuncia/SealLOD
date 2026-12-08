#ifndef MATERIALS_MATERIAL_GEOMETRY_HLSLI
#define MATERIALS_MATERIAL_GEOMETRY_HLSLI

// materials.geometry.v1: the geometry a material is evaluated on. The host reconstructs it (for BasicRenderer: the CLod
// fetch, skinning, Reyes patches, voxels; Materials_Module_Plan.md MM5) and hands the module one sample per pixel or hit.
//
// The module's material evaluation (MaterialEvaluateAtGeometry) takes a MaterialGeometrySample and the sample's UV sets
// (MaterialUvCache, MaterialUvBindings), which the host fills because it owns the vertex layout. Geometry-side decisions
// that need the material (which derivatives to compute, Reyes displacement and its geometric-normal blend, a cluster's
// normal spread) stay on the host's side of the call.
//
// Stage 8 adds the entry points the module's evaluation pass calls itself: MaterialsHostLoadPixelGeometry(pixel) and
// MaterialsHostHitGeometry(...) (MaterialsHost/materials_geometry.hlsli). Until then the host's resolve builds the sample
// and calls the module.

struct MaterialGeometrySample
{
    float3 positionWS;
    float3 dpdxWS;              // Screen derivatives of positionWS (zero where the host computed none).
    float3 dpdyWS;
    float3 positionOS;
    float3 dpdxOS;
    float3 dpdyOS;
    float3 normalWS;            // The shading normal before the material's normal map.
    float3 normalOS;
    float4 tangentWS;           // w: bitangent sign. (1, 0, 0, 0) without a tangent frame.
    float3x3 normalMatrix;      // Object to world for normals.
    float3 vertexColor;
};

#endif // MATERIALS_MATERIAL_GEOMETRY_HLSLI
