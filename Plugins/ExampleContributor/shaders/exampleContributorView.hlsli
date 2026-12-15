#ifndef EXAMPLE_CONTRIBUTOR_VIEW_HLSLI
#define EXAMPLE_CONTRIBUTOR_VIEW_HLSLI

// Shader interface example.contributor.view (include/ExampleContributor/ExampleContributor.h kViewInterface): what the
// contributor's pass needs of the host's view and depth. The host implements the functions below in
// ExampleContributorHost/exampleContributorView.hlsli and lists the resources they read and write (with the slab tables the
// program's kernel reads) with its IShaderInterfaceService; the pass declares them.
//
// uint2 ExampleContributorViewExtent()
//     The surface's size in pixels.
// float3 ExampleContributorViewOrigin()
//     The main camera's position, world space.
// float3 ExampleContributorViewRay(uint2 pixel)
//     The unit world-space direction through the pixel's centre, away from the camera.
// float ExampleContributorViewLinearDepth(float3 positionWS)
//     A point's linear view depth, as the host's depth target holds it.
// float ExampleContributorViewSceneDepth(uint2 pixel)
//     The linear view depth of what the frame drew at the pixel so far (very large where nothing was drawn).
// void ExampleContributorViewWriteDepth(uint2 pixel, float3 positionWS)
//     The pixel now shows positionWS: the host's depth targets, in every form it keeps them.
// float2 ExampleContributorViewMotion(float3 positionWS)
//     The motion vector of a static point at positionWS: current minus previous unjittered NDC.

#include "ExampleContributorHost/exampleContributorView.hlsli"

#endif // EXAMPLE_CONTRIBUTOR_VIEW_HLSLI
