// The example contributor's pass (include/ExampleContributor/ExampleContributor.h): one thread a pixel casts the pixel's ray at
// the spheres, and where the nearest hit is nearer than what the frame drew there, runs the variant's material program at the hit
// with the module's own fetch (exampleContributorProgramHost.hlsli) and writes the surface and the depth.
//
// The surface write depends on the program (ExampleContributor.cpp declares a pipeline per variant):
//   MATERIALS_CONTRIBUTOR_RECORD_WORDS defined (a program that may give complex pixels, compiled with records): the fitted form,
//     stored with a record from the pool's tail (materials.surface.write.records, MaterialsWriteSurfaceForm). Every lane of a
//     wave reaches the write, hit or not: the wave allocates its records together.
//   otherwise (one slab): the guide closure on the slab path (materials.surface.write, MaterialsWriteSurface), as grass does.
//
// Root constants (src/ExampleContributor.cpp):
//   UintRootConstant0            the sphere count (at most 4)
//   UintRootConstant4 + 8 i ..   sphere i: centre xyz, radius, tint rgb (floats), one unused word

#include "ORGModuleServices/Modules/orgModuleAbi.hlsli"
#include "ExampleContributorShaders/exampleContributorView.hlsli"
#include "MaterialsShaders/include/materialSurfaceWrite.hlsli"
#include "MaterialsShaders/include/slabTableLoads.hlsli"
#include "MaterialsShaders/include/materialProgram.hlsli"
#include MATERIAL_PROGRAM_FILE
#include "MaterialsShaders/include/materialKernel.hlsli"
#if defined(MATERIALS_CONTRIBUTOR_RECORD_WORDS)
#include "MaterialsShaders/include/materialSurfaceWriteForm.hlsli"
#endif

#define EXAMPLE_CONTRIBUTOR_MAX_SPHERES 4u
#define EXAMPLE_CONTRIBUTOR_SEMANTIC_FAMILY 0xECu // kSemanticFamily

// Sphere i's centre and radius, and its tint (root constants are named, not indexed).
void ExampleContributorSphere(uint i, out float4 sphere, out float3 tint)
{
    uint4 a;
    uint4 b;
    if (i == 0u)
    {
        a = uint4(UintRootConstant4, UintRootConstant5, UintRootConstant6, UintRootConstant7);
        b = uint4(UintRootConstant8, UintRootConstant9, UintRootConstant10, UintRootConstant11);
    }
    else if (i == 1u)
    {
        a = uint4(UintRootConstant12, UintRootConstant13, UintRootConstant14, UintRootConstant15);
        b = uint4(UintRootConstant16, UintRootConstant17, UintRootConstant18, UintRootConstant19);
    }
    else if (i == 2u)
    {
        a = uint4(UintRootConstant20, UintRootConstant21, UintRootConstant22, UintRootConstant23);
        b = uint4(UintRootConstant24, UintRootConstant25, UintRootConstant26, UintRootConstant27);
    }
    else
    {
        a = uint4(UintRootConstant28, UintRootConstant29, UintRootConstant30, UintRootConstant31);
        b = uint4(UintRootConstant32, UintRootConstant33, UintRootConstant34, UintRootConstant35);
    }
    sphere = asfloat(a);
    tint = asfloat(b.xyz);
}

[numthreads(8, 8, 1)]
void ExampleContributorCS(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint2 extent = ExampleContributorViewExtent();
    const bool inside = all(dispatchThreadId.xy < extent);
    const uint2 pixel = min(dispatchThreadId.xy, extent - 1u);

    // The nearest sphere along the ray.
    const float3 origin = ExampleContributorViewOrigin();
    const float3 direction = ExampleContributorViewRay(pixel);
    const uint count = min(UintRootConstant0, EXAMPLE_CONTRIBUTOR_MAX_SPHERES);
    float nearest = 3.402823466e+38f;
    uint sphere = EXAMPLE_CONTRIBUTOR_MAX_SPHERES;
    for (uint i = 0u; i < count; ++i)
    {
        float4 s;
        float3 unusedTint;
        ExampleContributorSphere(i, s, unusedTint);
        const float3 oc = origin - s.xyz;
        const float b = dot(oc, direction);
        const float c = dot(oc, oc) - s.w * s.w;
        const float d = b * b - c;
        if (d < 0.0f)
        {
            continue;
        }
        const float t = -b - sqrt(d);
        if (t > 0.0f && t < nearest)
        {
            nearest = t;
            sphere = i;
        }
    }
    const float3 position = origin + direction * nearest;
    const bool hit = inside && sphere < count && ExampleContributorViewLinearDepth(position) < ExampleContributorViewSceneDepth(pixel);

    MaterialsHostKernelInput programInput = (MaterialsHostKernelInput)0;
    MaterialsForm form = (MaterialsForm)0;
    const float3 view = -direction;
    if (hit)
    {
        float4 s;
        float3 tint;
        ExampleContributorSphere(sphere, s, tint);
        const float3 normal = normalize(position - s.xyz);
        const float3 up = abs(normal.y) < 0.999f ? float3(0.0f, 1.0f, 0.0f) : float3(1.0f, 0.0f, 0.0f);
        const float3 tangent = normalize(cross(up, normal));
        programInput.sample.positionWS = position;
        programInput.sample.normalWS = normal;
        programInput.sample.tangentWS = tangent;
        programInput.sample.bitangentWS = cross(normal, tangent);
        programInput.sample.uv = float2(atan2(normal.z, normal.x) * (0.5f / 3.14159265f) + 0.5f, normal.y * 0.5f + 0.5f);
        programInput.sample.tint = tint;
        programInput.sample.cameraPosition = origin;
        MaterialsInstanceRow programRow = (MaterialsInstanceRow)0;
        form = MaterialsEvaluateFittedKernel(programInput, programRow, view, MATERIAL_PROGRAM::kFitSurfacePreset);
        ExampleContributorViewWriteDepth(pixel, position);
    }

    ContributorSurfaceInputs inputs = MakeContributorSurfaceInputs(SURFACE_CONTRIBUTOR_PATH_SLAB);
    inputs.objectId = uint2(sphere, 0u);
    inputs.materialId = uint2(0u, 0u);
    inputs.semanticFamily = EXAMPLE_CONTRIBUTOR_SEMANTIC_FAMILY;
    inputs.flags = 0u;
    inputs.motion = ExampleContributorViewMotion(position);
#if defined(MATERIALS_CONTRIBUTOR_RECORD_WORDS)
    MaterialsWriteSurfaceForm(pixel, hit, inputs, form);
#else
    if (hit)
    {
        const MaterialsTree tree = MaterialsTreeFromForm(form);
        const MaterialsClosure closure = tree.closures[max(MaterialsTreeGuideClosure(tree), 0)];
        inputs.normal = closure.normal;
        inputs.diffuseAlbedo = closure.diffuseAlbedo;
        inputs.opacity = tree.coverage;
        inputs.f0 = closure.f0;
        inputs.perceptualRoughness = closure.roughness;
        inputs.ambientOcclusion = tree.occlusion;
        inputs.emissive = tree.emission;
        MaterialsWriteSurface(pixel, inputs);
    }
#endif
}
