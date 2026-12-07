#ifndef VSM_HOST_VIEW_HLSLI
#define VSM_HOST_VIEW_HLSLI

// BasicRenderer's implementation of VsmHost/vsm_view.hlsli: macros reading the heap by the VSM's logical names
// (MakeBrVsmBindings binds them to the renderer's resources). Macros rather than wrapper functions, so the code DXC sees is
// unchanged.

#define VsmHostPrimaryLinearDepth() ResourceDescriptorHeap[ResourceDescriptorIndex(VsmIn::View::PrimaryLinearDepth)]

#endif // VSM_HOST_VIEW_HLSLI
