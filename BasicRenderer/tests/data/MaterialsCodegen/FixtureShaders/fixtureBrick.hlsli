#ifndef FIXTURE_BRICK_HLSLI
#define FIXTURE_BRICK_HLSLI

// MaterialsCodegenGpuTests' stand-in for custom_node.mtlx's fixture_brick (ND_fixture_brick): the constant outputs the f64
// reference's CPU twin returns (the test's customOutputs), so the test checks the call, not a brick pattern.
void FixtureBrick(MaterialsHostSample s, float2 texcoord, float2 brickSize, float mortarWidth, float3 brickColor, out float3 color, out float mortar)
{
    color = float3(0.55f, 0.2f, 0.12f);
    mortar = 0.25f;
}

#endif
