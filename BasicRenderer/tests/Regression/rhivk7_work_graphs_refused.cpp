// CLod's work graph modes on a device without work graphs (here: no device at all): the settings go back to the compute modes before
// the next frame, instead of a frame graph that cannot be built. CPU only.
// Exit codes: 0 pass, 1 the bug is there, 2 a control failed.
#include "seq_renderer_settings.h"

#include <ORGClusterLOD/Runtime/CLodOptions.h>

namespace {
using Culling = org::clod::CLodCullingBackend;
using SoftwareRaster = org::clod::CLodSoftwareRasterMode;

int Run() {
	const char* culling = org::clod::CLodCullingBackendSettingName;
	const char* raster = org::clod::CLodSoftwareRasterModeSettingName;
	auto& renderer = seq::MakeRenderer(br::pipeline::MakeSarpPipeline());
	if (!seq::Control(seq::Get<Culling>(culling) == Culling::PureCompute, "culling starts with compute")) return seq::kBroken;
	seq::Set<SoftwareRaster>(raster, SoftwareRaster::Disabled);
	seq::StartNextFrame(renderer);
	if (!seq::Control(seq::Get<SoftwareRaster>(raster) == SoftwareRaster::Disabled, "a mode that needs no work graph stays")) return seq::kBroken;

	seq::Set<Culling>(culling, Culling::WorkGraph);
	seq::Set<SoftwareRaster>(raster, SoftwareRaster::WorkGraph);
	seq::StartNextFrame(renderer);
	if (seq::Get<Culling>(culling) != Culling::PureCompute || seq::Get<SoftwareRaster>(raster) != SoftwareRaster::Compute) {
		std::printf("BUG rhivk-A2: expected compute culling (%d) and raster (%d), got %d and %d\n", static_cast<int>(Culling::PureCompute),
			static_cast<int>(SoftwareRaster::Compute), static_cast<int>(seq::Get<Culling>(culling)), static_cast<int>(seq::Get<SoftwareRaster>(raster)));
		return seq::kBug;
	}
	return seq::kPass;
}
}

int main() { return seq::Finish(&Run); }
