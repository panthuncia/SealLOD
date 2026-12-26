// Review 2026-12-26, area screen, F1 (CPU): CLod's AVBOIT shading raster is tested against the module's early depth, which marks
// where the transparent layers behind stop mattering. Its depth test has to keep the fragments in front of that depth and drop those
// behind it, with the depths the renderer's camera projection writes.
//
// The expected value comes from the projection: the primary camera's is infinite reversed Z (BasicRenderer/src/Scene/Scene.cpp,
// MakeInfiniteReverseZPerspectiveFovRH: clip z = near, clip w = the view distance), so a depth is near / distance, larger nearer.
// AvboitHardwareDepth (avboitCommon.hlsli) writes the early depth with the same projection.
#include <cstdint>
#include <cstdio>
#include <exception>

#include <BasicRenderer/Extensions/VirtualGeometry/CLodHost.h>
#include <ORGClusterLOD/Runtime/CLodRasterPipelines.h>
#include <ORGTransparency/OitPhase.h>

namespace {

constexpr float kNear = 0.1f;
float HardwareDepth(float distance) { return kNear / distance; }

bool Passes(rhi::CompareOp op, float fragment, float stored) {
	switch (op) {
	case rhi::CompareOp::Never: return false;
	case rhi::CompareOp::Less: return fragment < stored;
	case rhi::CompareOp::Equal: return fragment == stored;
	case rhi::CompareOp::LessEqual: return fragment <= stored;
	case rhi::CompareOp::Greater: return fragment > stored;
	case rhi::CompareOp::NotEqual: return fragment != stored;
	case rhi::CompareOp::GreaterEqual: return fragment >= stored;
	case rhi::CompareOp::Always: return true;
	}
	return false;
}

int Run() {
	br::render::EnsureBrCLodHostServices();
	const auto desc = org::clod::CLodHardwareRasterPipelineDesc(org::clod::CLodRasterOutputKind::AVBOITShading, 0u, false);
	// The control: a read-only depth test on a D32 target that keeps a fragment at the early depth itself, in either direction.
	if (!desc.depth || !desc.depth->depthEnable || desc.depth->depthWrite || !desc.depthFormat || *desc.depthFormat != rhi::Format::D32_Float ||
		!Passes(desc.depth->depthFunc, HardwareDepth(10.0f), HardwareDepth(10.0f)) || !(HardwareDepth(5.0f) > HardwareDepth(10.0f))) {
		std::puts("CONTROL failed: the AVBOIT shading pipeline has no read-only D32 depth test");
		return 2;
	}
	std::puts("CONTROL ok");
	const float early = HardwareDepth(10.0f);
	const bool front = Passes(desc.depth->depthFunc, HardwareDepth(5.0f), early);
	const bool behind = Passes(desc.depth->depthFunc, HardwareDepth(20.0f), early);
	// A pixel without an early depth holds the clear value: the farthest fragment has to pass there.
	if (!Passes(desc.depth->depthFunc, HardwareDepth(1.0e6f), org::oit::kEarlyDepthClear)) {
		std::puts("BUG screen-F1: expected a fragment 1000 km away kept where there is no early depth, got dropped");
		return 1;
	}
	if (!front || behind) {
		std::printf("BUG screen-F1: expected a fragment 5 m away kept and one 20 m away dropped by an early depth at 10 m, got %s and %s\n", front ? "kept" : "dropped",
			behind ? "kept" : "dropped");
		return 1;
	}
	return 0;
}

} // namespace

int main() {
	try {
		return Run();
	} catch (const std::exception& e) {
		std::fprintf(stderr, "BROKEN: %s\n", e.what());
		return 2;
	}
}
