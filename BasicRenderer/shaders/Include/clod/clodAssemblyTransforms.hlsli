#ifndef CLOD_ASSEMBLY_TRANSFORMS_HLSLI
#define CLOD_ASSEMBLY_TRANSFORMS_HLSLI

// CLod's assembly transforms (docs/merge_hierarchies.md): a part reached through a portal occurrence draws with that
// occurrence's transform (CLod::AssemblyTransforms) composed onto its drawing instance's transform. These are CLod's
// own functions, not host interface; they read the host's draw records and instance transforms only through
// host/clod_scene.hlsli's ClodHostLoadDrawRecord, ClodHostLoadInstanceTransform and ClodHostInstanceTransforms().
//
// Part of clod/clodAssembly.hlsli. The host's scene implementation includes it (once those three names are defined and its
// draw record helpers are declared), so CLod code reaches it through host/clod_scene.hlsli. Until the host's scene typedefs
// can come first without moving text, the bodies name BasicRenderer's types (PerObjectBuffer for ClodInstanceTransform,
// InstanceDrawRecordBuffer for ClodDrawRecord).

row_major float4x4 CLodAssemblyTransformToMatrix(ClusterLODAssemblyTransform transform)
{
    return float4x4(
        transform.row0.x, transform.row1.x, transform.row2.x, 0.0f,
        transform.row0.y, transform.row1.y, transform.row2.y, 0.0f,
        transform.row0.z, transform.row1.z, transform.row2.z, 0.0f,
        transform.row0.w, transform.row1.w, transform.row2.w, 1.0f);
}

ClusterLODAssemblyTransform CLodInvertAssemblyTransform(ClusterLODAssemblyTransform transform)
{
    const float3 r0 = transform.row0.xyz;
    const float3 r1 = transform.row1.xyz;
    const float3 r2 = transform.row2.xyz;
    const float3 c0 = cross(r1, r2);
    const float3 c1 = cross(r2, r0);
    const float3 c2 = cross(r0, r1);
    const float det = dot(r0, c0);
    if (abs(det) <= 1.0e-8f)
    {
        ClusterLODAssemblyTransform identityTransform;
        identityTransform.row0 = float4(1.0f, 0.0f, 0.0f, 0.0f);
        identityTransform.row1 = float4(0.0f, 1.0f, 0.0f, 0.0f);
        identityTransform.row2 = float4(0.0f, 0.0f, 1.0f, 0.0f);
        return identityTransform;
    }
    const float invDet = rcp(det);

    ClusterLODAssemblyTransform inverseTransform;
    inverseTransform.row0.xyz = float3(c0.x, c1.x, c2.x) * invDet;
    inverseTransform.row1.xyz = float3(c0.y, c1.y, c2.y) * invDet;
    inverseTransform.row2.xyz = float3(c0.z, c1.z, c2.z) * invDet;

    const float3 t = float3(transform.row0.w, transform.row1.w, transform.row2.w);
    inverseTransform.row0.w = -dot(inverseTransform.row0.xyz, t);
    inverseTransform.row1.w = -dot(inverseTransform.row1.xyz, t);
    inverseTransform.row2.w = -dot(inverseTransform.row2.xyz, t);
    return inverseTransform;
}

PerObjectBuffer ComposeAssemblyTransformForDrawRecord(InstanceDrawRecordBuffer record, uint assemblyTransformIndex)
{
    PerObjectBuffer objectData = ClodHostLoadInstanceTransform(record);
    if (assemblyTransformIndex == CLOD_ASSEMBLY_TRANSFORM_SENTINEL)
    {
        return objectData;
    }

    StructuredBuffer<ClusterLODAssemblyTransform> assemblyTransforms =
        ResourceDescriptorHeap[ResourceDescriptorIndex(CLod::AssemblyTransforms)];
    const ClusterLODAssemblyTransform assemblyTransform = assemblyTransforms[assemblyTransformIndex];
    const row_major matrix assemblyLocalToObject = CLodAssemblyTransformToMatrix(assemblyTransform);
    const row_major matrix assemblyObjectToLocal = CLodAssemblyTransformToMatrix(CLodInvertAssemblyTransform(assemblyTransform));
    objectData.model = mul(assemblyLocalToObject, objectData.model);
    objectData.prevModel = mul(assemblyLocalToObject, objectData.prevModel);
    objectData.modelInverse = mul(objectData.modelInverse, assemblyObjectToLocal);
    return objectData;
}

// ComposeAssemblyTransformForDrawRecord's pieces one at a time, from the instance transform's index, so a caller composes
// each where it uses it rather than holding all three and their inputs at once.
row_major float4x4 ComposeAssemblyModel(uint instanceTransformIndex, uint assemblyTransformIndex)
{
    StructuredBuffer<PerObjectBuffer> instanceTransforms = ClodHostInstanceTransforms();
    const row_major float4x4 model = instanceTransforms[instanceTransformIndex].model;
    if (assemblyTransformIndex == CLOD_ASSEMBLY_TRANSFORM_SENTINEL)
    {
        return model;
    }
    StructuredBuffer<ClusterLODAssemblyTransform> assemblyTransforms = ResourceDescriptorHeap[ResourceDescriptorIndex(CLod::AssemblyTransforms)];
    return mul(CLodAssemblyTransformToMatrix(assemblyTransforms[assemblyTransformIndex]), model);
}

// ComposeAssemblyModel for the previous frame's model.
row_major float4x4 ComposeAssemblyPrevModel(uint instanceTransformIndex, uint assemblyTransformIndex)
{
    StructuredBuffer<PerObjectBuffer> instanceTransforms = ClodHostInstanceTransforms();
    const row_major float4x4 prevModel = instanceTransforms[instanceTransformIndex].prevModel;
    if (assemblyTransformIndex == CLOD_ASSEMBLY_TRANSFORM_SENTINEL)
    {
        return prevModel;
    }
    StructuredBuffer<ClusterLODAssemblyTransform> assemblyTransforms = ResourceDescriptorHeap[ResourceDescriptorIndex(CLod::AssemblyTransforms)];
    return mul(CLodAssemblyTransformToMatrix(assemblyTransforms[assemblyTransformIndex]), prevModel);
}

// The part's assembly transform, or the identity for a draw without one.
ClusterLODAssemblyTransform LoadAssemblyTransformOrIdentity(uint assemblyTransformIndex)
{
    ClusterLODAssemblyTransform assembly;
    assembly.row0 = float4(1.0f, 0.0f, 0.0f, 0.0f);
    assembly.row1 = float4(0.0f, 1.0f, 0.0f, 0.0f);
    assembly.row2 = float4(0.0f, 0.0f, 1.0f, 0.0f);
    if (assemblyTransformIndex != CLOD_ASSEMBLY_TRANSFORM_SENTINEL)
    {
        StructuredBuffer<ClusterLODAssemblyTransform> assemblyTransforms = ResourceDescriptorHeap[ResourceDescriptorIndex(CLod::AssemblyTransforms)];
        assembly = assemblyTransforms[assemblyTransformIndex];
    }
    return assembly;
}

// Last frame's world position of a point in the part's space: the assembly (from LoadAssemblyTransformOrIdentity), then
// the previous model, as two vector-matrix products. Composing the matrices, or loading the assembly again here inside a
// branch, cost material evaluation ~35 registers on Zorah (129 against 94 without).
float3 AssemblyPrevWorldPosition(uint instanceTransformIndex, ClusterLODAssemblyTransform assembly, float3 positionLocal)
{
    StructuredBuffer<PerObjectBuffer> instanceTransforms = ClodHostInstanceTransforms();
    const float4 p = float4(positionLocal, 1.0f);
    const float3 positionObject = float3(dot(assembly.row0, p), dot(assembly.row1, p), dot(assembly.row2, p));
    return mul(float4(positionObject, 1.0f), instanceTransforms[instanceTransformIndex].prevModel).xyz;
}

row_major float4x4 ComposeAssemblyModelInverse(uint instanceTransformIndex, uint assemblyTransformIndex)
{
    StructuredBuffer<PerObjectBuffer> instanceTransforms = ClodHostInstanceTransforms();
    const row_major float4x4 modelInverse = instanceTransforms[instanceTransformIndex].modelInverse;
    if (assemblyTransformIndex == CLOD_ASSEMBLY_TRANSFORM_SENTINEL)
    {
        return modelInverse;
    }
    StructuredBuffer<ClusterLODAssemblyTransform> assemblyTransforms = ResourceDescriptorHeap[ResourceDescriptorIndex(CLod::AssemblyTransforms)];
    return mul(modelInverse, CLodAssemblyTransformToMatrix(CLodInvertAssemblyTransform(assemblyTransforms[assemblyTransformIndex])));
}

PerObjectBuffer LoadInstanceTransformForDrawRecordWithAssemblyTransform(InstanceDrawRecordBuffer record, uint assemblyTransformIndex)
{
    return ComposeAssemblyTransformForDrawRecord(record, assemblyTransformIndex);
}

void LoadClodRasterTransformForDrawRecord(
    InstanceDrawRecordBuffer record,
    uint assemblyTransformIndex,
    out row_major float4x4 model,
    out uint objectFlags)
{
    StructuredBuffer<PerObjectBuffer> instanceTransforms = ClodHostInstanceTransforms();
    const PerObjectBuffer objectData = instanceTransforms[record.instanceTransformIndex];
    model = objectData.model;
    objectFlags = objectData.objectFlags;

    if (assemblyTransformIndex != CLOD_ASSEMBLY_TRANSFORM_SENTINEL)
    {
        StructuredBuffer<ClusterLODAssemblyTransform> assemblyTransforms =
            ResourceDescriptorHeap[ResourceDescriptorIndex(CLod::AssemblyTransforms)];
        const ClusterLODAssemblyTransform assemblyTransform = assemblyTransforms[assemblyTransformIndex];
        const row_major float4x4 assemblyLocalToObject = CLodAssemblyTransformToMatrix(assemblyTransform);
        model = mul(assemblyLocalToObject, model);
        // A mirroring placement (a part portal occurrence) flips winding on top of the object's own.
        const float3x3 linearPart = float3x3(assemblyTransform.row0.xyz, assemblyTransform.row1.xyz, assemblyTransform.row2.xyz);
        if (determinant(linearPart) < 0.0f)
        {
            objectFlags ^= 1u; // OBJECT_FLAG_REVERSE_WINDING (vertex.hlsli)
        }
    }
}

PerObjectBuffer LoadInstanceTransformForDrawWithAssemblyTransform(uint drawRecordIndex, uint assemblyTransformIndex)
{
    return LoadInstanceTransformForDrawRecordWithAssemblyTransform(ClodHostLoadDrawRecord(drawRecordIndex), assemblyTransformIndex);
}

// Transitional: CLod call sites still use these host-style names from when the composition was host interface. They alias
// the functions above until those call sites are renamed.
#define ClodHostLoadAssemblyInstanceTransform LoadInstanceTransformForDrawRecordWithAssemblyTransform

#define ClodHostLoadAssemblyInstanceTransformForDraw LoadInstanceTransformForDrawWithAssemblyTransform

#define ClodHostLoadRasterTransform LoadClodRasterTransformForDrawRecord

#define ClodHostComposeAssemblyModel ComposeAssemblyModel

#define ClodHostComposeAssemblyPrevModel ComposeAssemblyPrevModel

#define ClodHostAssemblyPrevWorldPosition AssemblyPrevWorldPosition

#endif // CLOD_ASSEMBLY_TRANSFORMS_HLSLI
