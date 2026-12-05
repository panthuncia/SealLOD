#ifndef CLOD_SKINNING_BLEND_HLSLI
#define CLOD_SKINNING_BLEND_HLSLI

// Part of CLod skinning (see clodSkinning.hlsli): linear blend skinning over the host deformation interface, and
// conjugation of expanded assembly skin matrices into bucket-local space. IdentitySkinMatrix is defined here; a host's
// loads, included before this part, may declare it and call it.

#include "host/clod_deformation.hlsli"

void AddWeightedBoneSkinMatrix(
    inout float4x4 skinMatrix,
    inout float acceptedWeightSum,
    ClodSkinningInfo skinningInfo,
    uint jointIndex,
    float weight)
{
    if (weight > 0.0f && isfinite(weight) && jointIndex < ClodHostSkinSourceBoneCount(skinningInfo))
    {
        skinMatrix += weight * ClodHostLoadSkinMatrix(skinningInfo, jointIndex);
        acceptedWeightSum += weight;
    }
}

void AddWeightedPreviousBoneSkinMatrix(
    inout float4x4 skinMatrix,
    inout float acceptedWeightSum,
    ClodSkinningInfo skinningInfo,
    uint jointIndex,
    float weight)
{
    if (weight > 0.0f && isfinite(weight) && jointIndex < ClodHostSkinSourceBoneCount(skinningInfo))
    {
        skinMatrix += weight * ClodHostLoadPrevSkinMatrix(skinningInfo, jointIndex);
        acceptedWeightSum += weight;
    }
}

float4x4 IdentitySkinMatrix()
{
    return float4x4(
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f);
}

float4x4 BuildSkinMatrix(uint skinningInstanceSlot, SkinningInfluences skinning)
{
    if (!ClodHostIsValidSkinningSlot(skinningInstanceSlot))
    {
        return IdentitySkinMatrix();
    }

    ClodSkinningInfo skinningInfo = ClodHostLoadSkinningInfo(skinningInstanceSlot);
    float4x4 skinMatrix = (float4x4)0;
    float weightSum = 0.0f;
    AddWeightedBoneSkinMatrix(skinMatrix, weightSum, skinningInfo, skinning.joints0.x, skinning.weights0.x);
    if (any(skinning.weights0.yzw != 0.0f) || any(skinning.weights1 != 0.0f))
    {
        AddWeightedBoneSkinMatrix(skinMatrix, weightSum, skinningInfo, skinning.joints0.y, skinning.weights0.y);
        AddWeightedBoneSkinMatrix(skinMatrix, weightSum, skinningInfo, skinning.joints0.z, skinning.weights0.z);
        AddWeightedBoneSkinMatrix(skinMatrix, weightSum, skinningInfo, skinning.joints0.w, skinning.weights0.w);
        AddWeightedBoneSkinMatrix(skinMatrix, weightSum, skinningInfo, skinning.joints1.x, skinning.weights1.x);
        AddWeightedBoneSkinMatrix(skinMatrix, weightSum, skinningInfo, skinning.joints1.y, skinning.weights1.y);
        AddWeightedBoneSkinMatrix(skinMatrix, weightSum, skinningInfo, skinning.joints1.z, skinning.weights1.z);
        AddWeightedBoneSkinMatrix(skinMatrix, weightSum, skinningInfo, skinning.joints1.w, skinning.weights1.w);
    }
    // USD permits non-normalized weights, and some assembly geometry has no
    // authored influence at all.  An all-zero weighted matrix collapses those
    // vertices to the part origin and stretches every adjacent triangle.  A
    // missing influence is rigid/bind-pose geometry; otherwise normalize the
    // affine blend so its homogeneous component remains one.
    if (!isfinite(weightSum) || abs(weightSum) <= 1.0e-8f)
    {
        return IdentitySkinMatrix();
    }
    return skinMatrix * rcp(weightSum);
}

float4x4 BuildPreviousSkinMatrix(uint skinningInstanceSlot, SkinningInfluences skinning)
{
    if (!ClodHostIsValidSkinningSlot(skinningInstanceSlot))
    {
        return IdentitySkinMatrix();
    }

    ClodSkinningInfo skinningInfo = ClodHostLoadSkinningInfo(skinningInstanceSlot);
    float4x4 skinMatrix = (float4x4)0;
    float weightSum = 0.0f;
    AddWeightedPreviousBoneSkinMatrix(skinMatrix, weightSum, skinningInfo, skinning.joints0.x, skinning.weights0.x);
    AddWeightedPreviousBoneSkinMatrix(skinMatrix, weightSum, skinningInfo, skinning.joints0.y, skinning.weights0.y);
    AddWeightedPreviousBoneSkinMatrix(skinMatrix, weightSum, skinningInfo, skinning.joints0.z, skinning.weights0.z);
    AddWeightedPreviousBoneSkinMatrix(skinMatrix, weightSum, skinningInfo, skinning.joints0.w, skinning.weights0.w);
    AddWeightedPreviousBoneSkinMatrix(skinMatrix, weightSum, skinningInfo, skinning.joints1.x, skinning.weights1.x);
    AddWeightedPreviousBoneSkinMatrix(skinMatrix, weightSum, skinningInfo, skinning.joints1.y, skinning.weights1.y);
    AddWeightedPreviousBoneSkinMatrix(skinMatrix, weightSum, skinningInfo, skinning.joints1.z, skinning.weights1.z);
    AddWeightedPreviousBoneSkinMatrix(skinMatrix, weightSum, skinningInfo, skinning.joints1.w, skinning.weights1.w);
    return (!isfinite(weightSum) || abs(weightSum) <= 1.0e-8f)
        ? IdentitySkinMatrix()
        : skinMatrix * rcp(weightSum);
}

// Expanded assembly skeletons are evaluated in assembly-root space, while the
// vertices stored in an individual CLod bucket remain local to that bucket's
// authored assembly transform.  The normal object transform subsequently
// applies localToAssembly, so conjugate the expanded skin matrix back into the
// bucket's local space before applying it to a vertex:
//
//   pLocal * (T * S * inverse(T)) * T == pLocal * T * S
//
// This also keeps rigid and skinned paths using the same object transform.
float4x4 ConvertExpandedSkinMatrixToAssemblyLocal(
    float4x4 expandedSkinMatrix,
    uint assemblyTransformIndex)
{
    if (assemblyTransformIndex == CLOD_ASSEMBLY_TRANSFORM_SENTINEL)
    {
        return expandedSkinMatrix;
    }

    StructuredBuffer<ClusterLODAssemblyTransform> assemblyTransforms =
        ResourceDescriptorHeap[ResourceDescriptorIndex(CLod::AssemblyTransforms)];
    const ClusterLODAssemblyTransform assemblyTransform = assemblyTransforms[assemblyTransformIndex];
    const row_major float4x4 localToAssembly = CLodAssemblyTransformToMatrix(assemblyTransform);
    const row_major float4x4 assemblyToLocal =
        CLodAssemblyTransformToMatrix(CLodInvertAssemblyTransform(assemblyTransform));
    return mul(mul(localToAssembly, expandedSkinMatrix), assemblyToLocal);
}

float4x4 BuildAssemblyLocalSkinMatrix(
    uint skinningInstanceSlot,
    SkinningInfluences skinning,
    uint assemblyTransformIndex)
{
    return ConvertExpandedSkinMatrixToAssemblyLocal(
        BuildSkinMatrix(skinningInstanceSlot, skinning),
        assemblyTransformIndex);
}

float4x4 BuildPreviousAssemblyLocalSkinMatrix(
    uint skinningInstanceSlot,
    SkinningInfluences skinning,
    uint assemblyTransformIndex)
{
    return ConvertExpandedSkinMatrixToAssemblyLocal(
        BuildPreviousSkinMatrix(skinningInstanceSlot, skinning),
        assemblyTransformIndex);
}

float4x4 LoadAssemblyLocalBoneSkinMatrix(
    uint skinningInstanceSlot,
    uint jointIndex,
    uint assemblyTransformIndex)
{
    return ConvertExpandedSkinMatrixToAssemblyLocal(
        ClodHostLoadSkinMatrixForSlot(skinningInstanceSlot, jointIndex),
        assemblyTransformIndex);
}

float4x4 LoadPreviousAssemblyLocalBoneSkinMatrix(
    uint skinningInstanceSlot,
    uint jointIndex,
    uint assemblyTransformIndex)
{
    if (!ClodHostIsValidSkinningSlot(skinningInstanceSlot))
    {
        return IdentitySkinMatrix();
    }
    return ConvertExpandedSkinMatrixToAssemblyLocal(
        ClodHostLoadPrevSkinMatrix(ClodHostLoadSkinningInfo(skinningInstanceSlot), jointIndex),
        assemblyTransformIndex);
}

float4x4 LoadAssemblyLocalBoneInverseSkinMatrix(
    uint skinningInstanceSlot,
    uint jointIndex,
    uint assemblyTransformIndex)
{
    return ConvertExpandedSkinMatrixToAssemblyLocal(
        ClodHostLoadInverseSkinMatrix(skinningInstanceSlot, jointIndex),
        assemblyTransformIndex);
}

float3 ApplyAssemblySkinningToPosition(
    uint skinningInstanceSlot,
    SkinningInfluences skinning,
    uint assemblyTransformIndex,
    float3 position)
{
    const float4x4 skinMatrix = BuildAssemblyLocalSkinMatrix(
        skinningInstanceSlot,
        skinning,
        assemblyTransformIndex);
    return mul(float4(position, 1.0f), skinMatrix).xyz;
}

void ApplyAssemblySkinningToVertex(
    uint skinningInstanceSlot,
    SkinningInfluences skinning,
    uint assemblyTransformIndex,
    inout Vertex vertex)
{
    if (!ClodHostIsValidSkinningSlot(skinningInstanceSlot))
    {
        vertex.skinning = skinning;
        return;
    }

    const float4x4 skinMatrix = BuildAssemblyLocalSkinMatrix(
        skinningInstanceSlot,
        skinning,
        assemblyTransformIndex);
    vertex.position = mul(float4(vertex.position, 1.0f), skinMatrix).xyz;
    vertex.normal = normalize(mul(vertex.normal, (float3x3)skinMatrix));
    vertex.tangent.xyz = normalize(mul(vertex.tangent.xyz, (float3x3)skinMatrix));
    vertex.skinning = skinning;
}

float3 ApplySkinningToPosition(uint skinningInstanceSlot, SkinningInfluences skinning, float3 position)
{
    if (!ClodHostIsValidSkinningSlot(skinningInstanceSlot))
    {
        return position;
    }

    return mul(float4(position, 1.0f), BuildSkinMatrix(skinningInstanceSlot, skinning)).xyz;
}

void ApplySkinningToVertex(uint skinningInstanceSlot, SkinningInfluences skinning, inout Vertex vertex)
{
    if (!ClodHostIsValidSkinningSlot(skinningInstanceSlot))
    {
        vertex.skinning = skinning;
        return;
    }

    const float4x4 skinMatrix = BuildSkinMatrix(skinningInstanceSlot, skinning);
    vertex.position = mul(float4(vertex.position, 1.0f), skinMatrix).xyz;
    vertex.normal = normalize(mul(vertex.normal, (float3x3)skinMatrix));
    vertex.tangent.xyz = normalize(mul(vertex.tangent.xyz, (float3x3)skinMatrix));
    vertex.skinning = skinning;
}

#endif // CLOD_SKINNING_BLEND_HLSLI
