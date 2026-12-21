#ifndef EXAMPLE_PROVIDERS_HLSLI
#define EXAMPLE_PROVIDERS_HLSLI

// The example module's Function provider example.ripple (include/ExampleMaterialProviders/ExampleProviders.h; CPU twin
// RippleTwin), included by a program that binds it, after the materials module's program header (materialProgram.hlsli): it reads
// the sample's world position from the host like any program input. Its library declares orgmrequires="position", so every host
// fetches one for it.
#include "MaterialsShaders/include/materialInputIds.hlsli"

static const float kExampleRippleRadius = 3.0f;      // kRippleRadius
static const float kExampleRippleWavelength = 0.35f; // kRippleWavelength

// v = 0.5 + 0.5 cos(2 pi d / wavelength), d = |P.xz|, with its screen gradients through the position's; false past the radius.
bool ExampleRipple(MaterialsHostSample s, out float4 value, out float4 ddx, out float4 ddy)
{
    value = 0.0f.xxxx;
    ddx = 0.0f.xxxx;
    ddy = 0.0f.xxxx;
    float4 p, px, py;
    if (!MaterialsHostInput(s, MATERIALS_INPUT_HOST, MATERIALS_PROGRAM_INPUT_PWORLD, 0u, p, px, py))
    {
        return false;
    }
    const float d = length(p.xz);
    if (d > kExampleRippleRadius)
    {
        return false;
    }
    const float k = 6.283185307179586f / kExampleRippleWavelength;
    value = (0.5f + 0.5f * cos(k * d)).xxxx;
    // dv/dP = -0.5 k sin(k d) P.xz / d, chained through the position's gradients.
    const float2 g = d > 1e-6f ? (-0.5f * k * sin(k * d) / d) * p.xz : 0.0f.xx;
    ddx = dot(g, px.xz).xxxx;
    ddy = dot(g, py.xz).xxxx;
    return true;
}

#endif
