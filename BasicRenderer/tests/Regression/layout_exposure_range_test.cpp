// Auto exposure meters the luminance range its two passes state, 0.1 to 10 (CPU, no device).
// The passes' own Record functions run; only the last call, which binds a pipeline and dispatches, is replaced by one that keeps
// the root constants. The shaders bin log2(luminance) - MIN_LOG_LUMINANCE over the range (luminanceHistogram.hlsl, colorToBin) and
// turn the average back with exp2(... + MIN_LOG_LUMINANCE) (luminanceHistogramAverage.hlsl), so the lowest luminance the meter can
// report is exp2(MIN_LOG_LUMINANCE). The passes give the range as log2(10) - log2(0.1).
// Returns 0 pass, 1 bug, 2 broken control or setup.
#include "pch.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <exception>

// Everything the pass headers include, before the replacement below: it must apply to the passes' bodies alone.
#include "BasicRenderer/Extensions/RenderContext.h"
#include "Pipeline/PassSupport/PassRevision.h"
#include "Pipeline/PassSupport/RecordHelpers.h"
#include "Pipeline/PipelineState/PSOManager.h"
#include "Pipeline/PipelineState/PipelineDescs.h"
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include "Utilities/Utilities.h"
#include "BuiltinResources.h"

namespace br::render {
inline MiscConstants g_layoutTestConstants{};
inline void KeepConstantsInsteadOfDispatch(org::RecordingContext&, const br::PipelineState&, const MiscConstants& constants, uint32_t, uint32_t = 1,
	uint32_t = 1) {
	g_layoutTestConstants = constants;
}
}

#define DispatchCompute KeepConstantsInsteadOfDispatch
#include "PostProcessing/Exposure/RenderPasses/luminanceHistogram.h"
#include "PostProcessing/Exposure/RenderPasses/luminanceHistogramAverage.h"
#undef DispatchCompute

namespace {

int Test() {
	// A recording context with nothing in it: the replaced dispatch does not touch it.
	rhi::CommandListVTable commandTable{};
	commandTable.abi_version = rhi::RHI_CL_ABI_MIN;
	rhi::CommandList commands{ rhi::CommandListHandle{ 1, 1 } };
	commands.impl = &commandTable;
	commands.vt = &commandTable;
	org::PassRecordContext context(commands,
		std::make_shared<const org::FrozenExecutionBindings>(std::vector<org::FrozenExecutionBindings::ResourceBinding>{}));

	LuminanceHistogramPass::Record(LuminanceHistogramBindings{}, LuminanceHistogramFrame{ 1, 1 }, context);
	const float histogramLow = std::bit_cast<float>(br::render::g_layoutTestConstants[MIN_LOG_LUMINANCE]);
	const float histogramRange = 1.0f / std::bit_cast<float>(br::render::g_layoutTestConstants[INVERSE_LOG_LUM_RANGE]);
	LuminanceHistogramAveragePass::Record(LuminanceHistogramAverageBindings{}, LuminanceHistogramAverageFrame{ 64 }, context);
	const float averageLow = std::bit_cast<float>(br::render::g_layoutTestConstants[MIN_LOG_LUMINANCE]);
	const float averageRange = std::bit_cast<float>(br::render::g_layoutTestConstants[LOG_LUMINANCE_RANGE]);

	const float statedRange = std::log2(10.0f) - std::log2(0.1f);
	if (!(std::abs(histogramRange - statedRange) < 1.0e-3f && std::abs(averageRange - statedRange) < 1.0e-3f && histogramLow == averageLow)) {
		std::printf("CONTROL BROKEN: the histogram (from %g over %g) and the average (from %g over %g) do not share log2(10) - log2(0.1)\n", histogramLow,
			histogramRange, averageLow, averageRange);
		return 2;
	}
	std::printf("CONTROL ok: both passes use the same range of %g stops\n", averageRange);

	// What a uniform scene of a luminance is metered as, but for the bins' width.
	const auto metered = [&](float luminance) { return std::exp2(std::clamp(std::log2(luminance), averageLow, averageLow + averageRange)); };
	if (std::abs(metered(4.0f) - 4.0f) > 0.01f) {
		std::printf("CONTROL BROKEN: a scene of luminance 4 is metered as %g\n", metered(4.0f));
		return 2;
	}
	std::printf("CONTROL ok: a scene of luminance 4 is metered as %g\n", metered(4.0f));
	if (std::abs(metered(0.18f) - 0.18f) > 0.001f) {
		std::printf("BUG layout-2: expected a scene of luminance 0.18 to be metered as 0.18, got %g (the meter covers %g to %g, not 0.1 to 10)\n",
			metered(0.18f), std::exp2(averageLow), std::exp2(averageLow + averageRange));
		return 1;
	}
	std::printf("PASS\n");
	return 0;
}

} // namespace

int main() {
	int result = 2;
	try {
		result = Test();
	} catch (const std::exception& e) {
		std::printf("CONTROL BROKEN: exception: %s\n", e.what());
	}
	std::fflush(stdout);
	return result;
}
