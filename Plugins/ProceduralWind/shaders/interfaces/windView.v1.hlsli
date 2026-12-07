#ifndef WIND_INTERFACE_VIEW_V1_HLSLI
#define WIND_INTERFACE_VIEW_V1_HLSLI

// Shader interface wind.view.v1: the host's cameras, for visibility (frustum, screen size, occlusion against the linear
// depth pyramid) and the debug view.
//
// The host implements the functions below in WindHost/windView.v1.hlsli. They read wind's imports WindIn::Cameras and
// (optionally) WindIn::Frame, which a pass whose shader includes this header declares and the host binds to its own resources;
// the HLSL may name them either way.
//
// OrgCamera WindLoadCamera(uint index)
//     Row `index` of the host's camera buffer (IWindSceneSource's WindHostFrame::cameraIndex, the main view's).
// OrgCamera WindLoadMainCamera()
//     The frame's main camera.

#include "ORGModuleServices/Modules/orgSceneContracts.hlsli"
#include "WindHost/windView.v1.hlsli"

#endif // WIND_INTERFACE_VIEW_V1_HLSLI
