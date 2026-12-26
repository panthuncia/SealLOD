// The FidelityFX API module layout_fsr_jitter_test loads in place of amd_fidelityfx_dx12.dll: it does no GPU work and keeps
// the numbers of the last upscale dispatch.
#include <cstdint>

#include "ThirdParty/FFX/ffx_api.h"
#include "ThirdParty/FFX/ffx_upscale.h"

namespace {
uint32_t g_dispatches = 0;
float g_last[4]{};
int g_context = 0;
}

extern "C" {

__declspec(dllexport) ffxReturnCode_t ffxCreateContext(ffxContext* context, ffxCreateContextDescHeader*, const ffxAllocationCallbacks*) {
	*context = &g_context;
	return FFX_API_RETURN_OK;
}
__declspec(dllexport) ffxReturnCode_t ffxDestroyContext(ffxContext* context, const ffxAllocationCallbacks*) {
	*context = nullptr;
	return FFX_API_RETURN_OK;
}
__declspec(dllexport) ffxReturnCode_t ffxConfigure(ffxContext*, const ffxConfigureDescHeader*) { return FFX_API_RETURN_OK; }
__declspec(dllexport) ffxReturnCode_t ffxQuery(ffxContext*, ffxQueryDescHeader*) { return FFX_API_RETURN_OK; }
__declspec(dllexport) ffxReturnCode_t ffxDispatch(ffxContext*, const ffxDispatchDescHeader* desc) {
	if (desc->type == FFX_API_DISPATCH_DESC_TYPE_UPSCALE) {
		const auto* upscale = reinterpret_cast<const ffxDispatchDescUpscale*>(desc);
		++g_dispatches;
		g_last[0] = upscale->jitterOffset.x;
		g_last[1] = upscale->jitterOffset.y;
		g_last[2] = upscale->motionVectorScale.x;
		g_last[3] = upscale->motionVectorScale.y;
	}
	return FFX_API_RETURN_OK;
}

// The test's own export: how many upscale dispatches ran, and the last one's jitter offset and motion vector scale.
__declspec(dllexport) uint32_t layout_LastUpscale(float* values) {
	for (int i = 0; i < 4; ++i) values[i] = g_last[i];
	return g_dispatches;
}

}
