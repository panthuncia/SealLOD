#ifndef MATERIALS_MATERIAL_PARALLAX_HLSLI
#define MATERIALS_MATERIAL_PARALLAX_HLSLI

// br_parallax_uv: parallax occlusion mapping as a custom node (SlabCore MaterialLibrary.h ParallaxUvDef; Materials_Cutover.md
// stage 4b, decision C9). A march has a loop, which a material graph cannot express (Materials_Language_Reference.md §3.8).
// SlabCore's ParallaxUvTwin is the CPU twin, operation for operation in float.
//
// The march is BasicRenderer's parallax.hlsli ParallaxOcclusionUv (Risser, Shah and Pattanaik's secant refinement): the view
// direction in the tangent frame with a softened z, height bounds centred on 0.5, a minimum step from the ray's length on
// screen (half a pixel), at most `steps` steps, one refinement sample. It returns the coordinate only; samples at the result
// take the input coordinate's gradients (rule passthrough:texcoord).
//
// Everything arrives through inputs, so the node needs nothing from a host: the height map as a texture handle, the
// coordinate as a dual (MaterialX space, v up), the coordinate's tangent frame (tangent along +u, bitangent along +v, both
// in world space and scaled alike; the frame is normalised by the longer of the two, as a cotangent frame is), the world
// normal and the view direction (MaterialX viewdirection: from the camera to the sample). A zero scale, frame or view
// returns the coordinate unchanged.

#include "MaterialsShaders/include/materialProgram.hlsli"

#define MATERIALS_PARALLAX_PIXELS_PER_MIN_STEP 0.5f
#define MATERIALS_PARALLAX_SURFACE_GAP_STEP 0.5f
#define MATERIALS_PARALLAX_REFINE_SAMPLES 1u

struct MaterialsParallaxMarch
{
    float bound; // the next bound to sample
    float minStep;
    float hitBound;
    float hitF;
    float missBound;
    float missF;
    uint refineSamplesLeft;
    bool bracketed;
    bool finished;
};

// Length on screen of a coordinate offset, given the coordinate's screen gradients.
float MaterialsParallaxRayLengthPixels(float2 ray, float2 ddx, float2 ddy)
{
    const float det = ddx.x * ddy.y - ddx.y * ddy.x;
    if (abs(det) < 1.0e-12f)
    {
        return length(ray) * rcp(sqrt(max(max(dot(ddx, ddx), dot(ddy, ddy)), 1.0e-12f)));
    }
    return length(float2(ray.x * ddy.y - ray.y * ddy.x, ddx.x * ray.y - ddx.y * ray.x)) * rcp(abs(det));
}

float MaterialsParallaxSecantBound(float boundA, float fA, float boundB, float fB)
{
    const float denominator = fB - fA;
    const float root = abs(denominator) > 1.0e-5f ? (boundA * fB - boundB * fA) / denominator : 0.5f * (boundA + boundB);
    return clamp(root, min(boundA, boundB), max(boundA, boundB));
}

MaterialsParallaxMarch MaterialsParallaxMarchBegin(float top, float rayLengthPixels, uint maxSteps)
{
    // Clamped as a float, so a huge length (no gradients: the finest footprint) cannot overflow the conversion.
    const float wanted = ceil(rayLengthPixels * rcp(MATERIALS_PARALLAX_PIXELS_PER_MIN_STEP));
    const uint stepCount = (uint)clamp(wanted, 1.0f, (float)max(maxSteps, 1u));
    MaterialsParallaxMarch march;
    march.bound = top;
    march.minStep = top * rcp((float)stepCount);
    march.hitBound = top;
    march.hitF = 0.0f;
    march.missBound = top;
    march.missF = 0.0f;
    march.refineSamplesLeft = MATERIALS_PARALLAX_REFINE_SAMPLES;
    march.bracketed = false;
    march.finished = false;
    return march;
}

void MaterialsParallaxMarchAdvance(inout MaterialsParallaxMarch march, float height)
{
    const float f = march.bound - height;
    if (!march.bracketed && f > 0.0f)
    {
        march.missBound = march.bound;
        march.missF = f;
        if (march.bound <= 0.0f)
        {
            // Never hit: the bottom of the volume.
            march.hitBound = 0.0f;
            march.hitF = 0.0f;
            march.finished = true;
            return;
        }
        march.bound = max(march.bound - max(march.minStep, MATERIALS_PARALLAX_SURFACE_GAP_STEP * f), 0.0f);
        return;
    }
    if (march.bracketed)
    {
        march.refineSamplesLeft--;
    }
    else if (march.missF <= 0.0f)
    {
        // A hit on the first sample has no ray above the surface to refine against.
        march.refineSamplesLeft = 0u;
    }
    march.bracketed = true;
    if (f <= 0.0f)
    {
        march.hitBound = march.bound;
        march.hitF = f;
    }
    else
    {
        march.missBound = march.bound;
        march.missF = f;
    }
    march.finished = march.refineSamplesLeft == 0u;
    march.bound = MaterialsParallaxSecantBound(march.hitBound, march.hitF, march.missBound, march.missF);
}

// The custom node's function (the generated call passes the sample, then the inputs in definition order, the passthrough
// input as a dual, then the output).
void BrParallaxUv(MaterialsHostSample s, MaterialsTexture heightmap, int channel, float2 texcoord, float2 texcoordDdx, float2 texcoordDdy, float scale,
    float steps, float3 tangent, float3 bitangent, float3 normal, float3 view, out float2 texcoordOut)
{
    texcoordOut = texcoord;
    const float maxHeight = max(scale, 0.0f);
    const float frameScale = max(dot(tangent, tangent), dot(bitangent, bitangent));
    if (!(maxHeight > 1.0e-5f) || !(frameScale > 1.0e-30f) || !(dot(view, view) > 0.0f))
    {
        return;
    }
    // The view in the tangent frame, z softened so grazing rays do not run off (parallax.hlsli ParallaxViewDirectionTS).
    const float invFrame = rsqrt(frameScale);
    const float3 toViewer = -view;
    float3 viewTS = normalize(float3(dot(tangent, toViewer) * invFrame, dot(bitangent, toViewer) * invFrame, dot(normal, toViewer)));
    float denominator = viewTS.z * 0.7f + 0.3f;
    denominator = denominator >= 0.0f ? max(denominator, 0.15f) : min(denominator, -0.15f);
    const float2 rayPerBound = -(viewTS.xy / denominator) * maxHeight;

    // Heights sample in D3D texture space (v down) with the coordinate's gradients.
    const float2 ddxD3d = float2(texcoordDdx.x, -texcoordDdx.y);
    const float2 ddyD3d = float2(texcoordDdy.x, -texcoordDdy.y);
    const uint c = (uint)clamp(channel, 0, 3);
    MaterialsParallaxMarch march = MaterialsParallaxMarchBegin(1.0f, MaterialsParallaxRayLengthPixels(rayPerBound, texcoordDdx, texcoordDdy),
        (uint)max(steps, 1.0f));
    [loop]
    while (!march.finished)
    {
        const float2 at = texcoord + rayPerBound * (march.bound - 0.5f);
        const float4 texel = MaterialsHostSampleRole(s, heightmap.entry, heightmap.role, MATERIALS_SAMPLE_CUSTOM, float2(at.x, 1.0f - at.y), ddxD3d, ddyD3d);
        MaterialsParallaxMarchAdvance(march, texel[c]);
    }
    texcoordOut = texcoord + rayPerBound * (MaterialsParallaxSecantBound(march.hitBound, march.hitF, march.missBound, march.missF) - 0.5f);
}

#endif // MATERIALS_MATERIAL_PARALLAX_HLSLI
