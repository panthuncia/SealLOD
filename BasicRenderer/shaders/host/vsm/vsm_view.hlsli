#ifndef HOST_VSM_VIEW_HLSLI
#define HOST_VSM_VIEW_HLSLI

// The VSM host view interface: what the virtual shadow map's page management reads from the host's views and does not get
// from Vsm::Frame. The host supplies the functions behind these names (as functions or macros); BasicRenderer's
// implementation is include/vsmHostView.hlsli. The resources behind them are the VSM's logical inputs VsmIn::View::*
// (ORGVirtualShadowMaps/VsmNames.h), which the host binds to its own through org::ModuleBindings.
//
// Functions:
//   Texture2D<float> VsmHostPrimaryLinearDepth()                  the primary view's linear depth (VsmIn::View::PrimaryLinearDepth);
//                                                                 0x7F7FFFFF marks a texel with no surface

#include "include/vsmHostView.hlsli"

#endif // HOST_VSM_VIEW_HLSLI
