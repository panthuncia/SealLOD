// A transparency sample provider (T4): non-CLod geometry composited through the transparency module. It draws a ring of
// ray-traced sphere impostors (one camera-facing quad each) in the module's three phases and touches AVBOIT only through
// oit.fragment.v1 (OitShaders/include/oitFragment.hlsli) and the frame only through oit.view.v1 (host/oit_view.hlsli). Occlusion
// by the opaque frame uses the host's linear depth, bound to the logical slot OitIn::LinearDepth. Shading is its own: each
// sphere is a tinted, softly lit glass ball, so the sample needs no host shading interface.

#include "host/oit_view.hlsli"
#include "OitShaders/include/avboitTypes.hlsli"
#include "OitShaders/include/oitFragment.hlsli"
#include "OitShaders/OIT/Samples/oitSampleSpheresRootConstants.h"

struct OitSampleVSOutput
{
    float4 position : SV_Position;
    float3 positionWS : TEXCOORD0;
    nointerpolation float4 sphere : TEXCOORD1; // centre (world space), radius
    nointerpolation float3 tint : TEXCOORD2;
};

float3 OitSampleSphereCenter(uint index, uint count)
{
    const float angle = 6.2831853f * (float)index / (float)max(count, 1u);
    const float ringRadius = asfloat(OIT_SAMPLE_SPHERES_RING_RADIUS);
    return float3(asfloat(OIT_SAMPLE_SPHERES_CENTER_X), asfloat(OIT_SAMPLE_SPHERES_CENTER_Y), asfloat(OIT_SAMPLE_SPHERES_CENTER_Z))
        + float3(cos(angle), 0.25f * sin(3.0f * angle), sin(angle)) * ringRadius;
}

float3 OitSampleTint(uint index)
{
    const float3 tints[4] = { float3(0.9f, 0.25f, 0.2f), float3(0.2f, 0.8f, 0.3f), float3(0.25f, 0.4f, 0.95f), float3(0.95f, 0.85f, 0.2f) };
    return tints[index & 3u];
}

// One camera-facing quad (triangle strip, four vertices) per sphere instance, a little larger than the sphere.
[shader("vertex")]
OitSampleVSOutput OitSampleSpheresVSMain(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    ConstantBuffer<OitViewConstants> view = OitHostViewConstants();
    StructuredBuffer<OitCamera> cameras = OitHostCameras();
    const OitCamera camera = cameras[OitViewMainCameraIndex(view)];
    const uint count = OIT_SAMPLE_SPHERES_COUNT;
    const float radius = asfloat(OIT_SAMPLE_SPHERES_SPHERE_RADIUS);
    const float3 center = OitSampleSphereCenter(instanceId, count);

    const float3 toCamera = normalize(OitCameraPosition(camera) - center);
    const float3 up = abs(toCamera.y) > 0.99f ? float3(1.0f, 0.0f, 0.0f) : float3(0.0f, 1.0f, 0.0f);
    const float3 right = normalize(cross(up, toCamera));
    const float3 quadUp = cross(toCamera, right);
    const float2 corner = float2((vertexId & 1u) ? 1.0f : -1.0f, (vertexId & 2u) ? 1.0f : -1.0f);
    // Pulled towards the camera by the radius so the quad is in front of the whole sphere.
    const float3 positionWS = center + toCamera * radius + (right * corner.x + quadUp * corner.y) * radius * 1.5f;

    OitSampleVSOutput output;
    output.position = mul(float4(positionWS, 1.0f), OitCameraViewProjection(camera));
    output.positionWS = positionWS;
    output.sphere = float4(center, radius);
    output.tint = OitSampleTint(instanceId);
    return output;
}

struct OitSampleHit
{
    float linearDepth;
    float3 positionWS;
    float3 normalWS;
    uint2 pixel; // full resolution
    uint2 lowPixel;
    CLodAVBOITConfig config;
};

// Traces the fragment's camera ray against its sphere and tests the hit against the opaque frame. False: no visible hit.
bool OitSampleTrace(OitSampleVSOutput input, out OitSampleHit hit)
{
    hit = (OitSampleHit)0;
    ConstantBuffer<OitViewConstants> view = OitHostViewConstants();
    StructuredBuffer<OitCamera> cameras = OitHostCameras();
    const OitCamera camera = cameras[OitViewMainCameraIndex(view)];
    StructuredBuffer<CLodAVBOITConfig> configs = ResourceDescriptorHeap[OIT_SAMPLE_SPHERES_CONFIG_DESCRIPTOR_INDEX];
    hit.config = configs[0];

    const uint2 rasterPixel = (uint2)input.position.xy;
    if (OIT_SAMPLE_SPHERES_LOW_RESOLUTION != 0u)
    {
        hit.lowPixel = rasterPixel;
        hit.pixel = min(rasterPixel * CLOD_AVBOIT_VBOIT_DEFAULT_DOWNSAMPLE_FACTOR + CLOD_AVBOIT_VBOIT_DEFAULT_DOWNSAMPLE_FACTOR / 2u,
            uint2(OitViewScreenResX(view) - 1u, OitViewScreenResY(view) - 1u));
    }
    else
    {
        hit.pixel = rasterPixel;
        hit.lowPixel = rasterPixel / CLOD_AVBOIT_VBOIT_DEFAULT_DOWNSAMPLE_FACTOR;
    }
    if (hit.lowPixel.x >= hit.config.lowResolutionWidth || hit.lowPixel.y >= hit.config.lowResolutionHeight)
    {
        return false;
    }

    const float3 origin = OitCameraPosition(camera);
    const float3 direction = normalize(input.positionWS - origin);
    const float3 offset = origin - input.sphere.xyz;
    const float b = dot(offset, direction);
    const float c = dot(offset, offset) - input.sphere.w * input.sphere.w;
    const float discriminant = b * b - c;
    if (discriminant < 0.0f)
    {
        return false;
    }
    const float t = -b - sqrt(discriminant);
    if (t <= 0.0f)
    {
        return false;
    }
    hit.positionWS = origin + direction * t;
    hit.normalWS = normalize(hit.positionWS - input.sphere.xyz);
    hit.linearDepth = -mul(float4(hit.positionWS, 1.0f), OitCameraView(camera)).z;

    Texture2D<float> opaqueLinearDepth = ResourceDescriptorHeap[ResourceDescriptorIndex(OitIn::LinearDepth)];
    return hit.linearDepth < opaqueLinearDepth[hit.pixel];
}

float OitSampleAlpha(OitSampleHit hit, float3 viewWS)
{
    // Thicker at grazing angles, like a glass shell.
    const float facing = saturate(dot(hit.normalWS, -viewWS));
    return saturate(asfloat(OIT_SAMPLE_SPHERES_ALPHA) * (1.0f + 1.5f * pow(1.0f - facing, 3.0f)));
}

[shader("pixel")]
void OitSampleSpheresOccupancyPSMain(OitSampleVSOutput input)
{
    OitSampleHit hit;
    if (!OitSampleTrace(input, hit))
    {
        return;
    }
    OitWriteOccupancy(hit.config, hit.lowPixel, hit.linearDepth);
}

[shader("pixel")]
void OitSampleSpheresCapturePSMain(OitSampleVSOutput input)
{
    OitSampleHit hit;
    if (!OitSampleTrace(input, hit))
    {
        return;
    }
    ConstantBuffer<OitViewConstants> view = OitHostViewConstants();
    StructuredBuffer<OitCamera> cameras = OitHostCameras();
    const OitCamera camera = cameras[OitViewMainCameraIndex(view)];
    const float3 viewWS = normalize(hit.positionWS - OitCameraPosition(camera));
    const float alpha = OitSampleAlpha(hit, viewWS);
    OitCaptureExtinction(hit.config, hit.lowPixel, hit.linearDepth, alpha, input.tint, 1.0f);
}

struct OitSampleShadeOutput
{
    float4 accumulation : SV_Target0;
    float4 normalization : SV_Target1;
    float4 shadingExtinction : SV_Target2;
};

[shader("pixel")]
OitSampleShadeOutput OitSampleSpheresShadePSMain(OitSampleVSOutput input)
{
    OitSampleShadeOutput output = (OitSampleShadeOutput)0;
    OitSampleHit hit;
    if (!OitSampleTrace(input, hit))
    {
        return output;
    }
    ConstantBuffer<OitViewConstants> view = OitHostViewConstants();
    StructuredBuffer<OitCamera> cameras = OitHostCameras();
    const OitCamera camera = cameras[OitViewMainCameraIndex(view)];
    const float3 viewWS = normalize(hit.positionWS - OitCameraPosition(camera));
    const float alpha = OitSampleAlpha(hit, viewWS);

    float3 transmittance;
    if (!OitShadeTransmittance(hit.config, view, hit.pixel, hit.linearDepth, transmittance))
    {
        return output;
    }
    // A fixed key light from above plus a rim; radiance in the HDR target's units (a lit scene is around 1).
    const float3 lightDirection = normalize(float3(0.3f, 1.0f, 0.2f));
    const float diffuse = 0.25f + 0.75f * saturate(dot(hit.normalWS, lightDirection));
    const float3 halfVector = normalize(lightDirection - viewWS);
    const float specular = pow(saturate(dot(hit.normalWS, halfVector)), 64.0f);
    const float3 radiance = input.tint * diffuse + specular.xxx * 4.0f;
    OitShadeOutputs(alpha, input.tint, transmittance, radiance, output.accumulation, output.normalization, output.shadingExtinction);
    return output;
}
