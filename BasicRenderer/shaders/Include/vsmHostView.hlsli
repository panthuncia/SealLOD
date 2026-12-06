#ifndef VSM_HOST_VIEW_HLSLI
#define VSM_HOST_VIEW_HLSLI

// BasicRenderer's implementation of host/vsm_view.hlsli: the VSM's view types are BasicRenderer's GPU structs behind typedefs,
// and its functions are macros reading the heap by the VSM's logical names (MakeBrVsmBindings binds them to the renderer's
// buffers). Macros rather than wrapper functions, as in clodHostSceneMacros.hlsli, so the code DXC sees is unchanged.

#include "include/structs.hlsli"

typedef Camera VsmCamera;
typedef PerFrameBuffer VsmFrameConstants;

#define VsmHostCameras() ResourceDescriptorHeap[ResourceDescriptorIndex(VsmIn::View::Cameras)]

#define VsmHostFrameConstants() ResourceDescriptorHeap[ResourceDescriptorIndex(VsmIn::View::FrameConstants)]

#define VsmHostFrameIndex(f) ((f).frameIndex)

#define VsmHostDirectionalClipmapCount(f) ((f).numDirectionalClipmaps)

#define VsmHostPrimaryLinearDepth() ResourceDescriptorHeap[ResourceDescriptorIndex(VsmIn::View::PrimaryLinearDepth)]

#endif // VSM_HOST_VIEW_HLSLI
