// The FidelityFX API module bruse_FsrHistoryReset loads in place of amd_fidelityfx_dx12.dll: it does no GPU work and counts
// the upscale dispatches and those that asked for a history reset. The test can make the next dispatch fail.
#include <cstdint>

#include "ThirdParty/FFX/ffx_api.h"
#include "ThirdParty/FFX/ffx_upscale.h"

namespace {
uint32_t g_dispatches = 0;
uint32_t g_resets = 0;
bool g_failNext = false;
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
		++g_dispatches;
		if (reinterpret_cast<const ffxDispatchDescUpscale*>(desc)->reset) ++g_resets;
		if (g_failNext) {
			g_failNext = false;
			return FFX_API_RETURN_ERROR_RUNTIME_ERROR;
		}
	}
	return FFX_API_RETURN_OK;
}

// The test's own exports.
__declspec(dllexport) uint32_t bruse_FakeFfxDispatches() { return g_dispatches; }
__declspec(dllexport) uint32_t bruse_FakeFfxResets() { return g_resets; }
__declspec(dllexport) void bruse_FakeFfxFailNext() { g_failNext = true; }

}
