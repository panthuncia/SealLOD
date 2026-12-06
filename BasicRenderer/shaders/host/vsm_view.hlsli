#ifndef HOST_VSM_VIEW_HLSLI
#define HOST_VSM_VIEW_HLSLI

// The VSM host view interface: everything the virtual shadow map's page management reads from the host's views and frame goes
// through these names. The host supplies the types and functions behind them (as functions or macros); BasicRenderer's
// implementation is include/vsmHostView.hlsli. The resources behind them are the VSM's logical inputs VsmIn::View::*
// (VSM/VsmNames.h), which the host binds to its own through org::ModuleBindings.
//
// Types:
//   VsmCamera              a camera buffer row; the VSM reads .view (row-major world-to-view, OMS OrgCamera's layout)
//   VsmFrameConstants      the frame's constants, read only through the accessors below
//
// Functions:
//   StructuredBuffer<VsmCamera> VsmHostCameras()                  views by camera buffer index (VsmIn::View::Cameras)
//   ConstantBuffer<VsmFrameConstants> VsmHostFrameConstants()     this frame's constants (VsmIn::View::FrameConstants); the
//                                                                 VSM only initializes a ConstantBuffer<VsmFrameConstants>
//                                                                 from it, so a host may define it as a macro (BR does)
//   uint VsmHostFrameIndex(VsmFrameConstants f)                   the frame's index, increasing by one per frame
//   uint VsmHostDirectionalClipmapCount(VsmFrameConstants f)      the frame's active directional clipmap count
//   Texture2D<float> VsmHostPrimaryLinearDepth()                  the primary view's linear depth (VsmIn::View::PrimaryLinearDepth);
//                                                                 0x7F7FFFFF marks a texel with no surface

#include "include/vsmHostView.hlsli"

#endif // HOST_VSM_VIEW_HLSLI
