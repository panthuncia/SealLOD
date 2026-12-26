// What the renderer decides about lights on the CPU, without a device or a window:
// 1. SelectFrameLights: the counts and the sun a frame's constants give come from the publication whose tables the frame reads.
// 2. EnvironmentCacheKey: a replaced HDRI gets new names for its cached cubemaps, an unchanged one keeps them.
// 3. The CLod material shade interface requires no light grid, which a graph without clustered lighting does not have.
// Returns 0 pass, 1 bug, 2 broken control or setup.
#include "pch.h"

#include "BuiltinResources.h"
#include "Integrations/CLod/BrCLodBindings.h"
#include "Lighting/Environment/EnvironmentManager.h"

#include <BasicRenderer/Streaming/LightStateArtifacts.h>
#include <ORGClusterLOD/Runtime/CLodShaderInterfaces.h>
#include <ORGModuleServices/Modules/DefaultModuleHost.h>
#include <ORGModuleServices/VersionedBufferBuild.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

namespace light_values_test {

int g_result = 0;

void Expect(bool condition, const char* text) {
	if (condition) return;
	std::printf("BUG %s\n", text);
	if (g_result == 0) g_result = 1;
}

void Control(bool condition, const char* text) {
	if (condition) return;
	std::printf("BROKEN control: %s\n", text);
	g_result = 2;
}

void FrameValuesFollowTheTables() {
	const br::render::FrameLights live{ .lightCount = 100, .directionalLightCount = 2, .sunLightIndex = 7, .sunLightSlot = 9 };
	Control(br::render::SelectFrameLights(nullptr, live).lightCount == 100u, "without a publication the live values are used");

	br::render::PublishedLightTableState published;
	static_cast<br::render::FrameLights&>(published) = { .lightCount = 3, .directionalLightCount = 1, .sunLightIndex = 0, .sunLightSlot = 1 };
	Expect(br::render::SelectFrameLights(&published, live).lightCount == 100u,
		"light-2: a publication without uploaded tables leaves the shaders on the live buffers, which the live count describes");
	published.tableVersions.resize(br::render::LightTableFamilyCount);
	const br::render::FrameLights frame = br::render::SelectFrameLights(&published, live);
	Expect(frame.lightCount == 3u && frame.directionalLightCount == 1u, "light-2: the counts are those of the published tables");
	Expect(frame.sunLightIndex == 0u && frame.sunLightSlot == 1u, "light-2: the sun is the published tables' one");
}

void ReplacedEnvironmentGetsNewNames() {
	namespace fs = std::filesystem;
	const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
	const fs::path directory = fs::temp_directory_path() / ("light_environment_" + std::to_string(stamp));
	const fs::path hdri = directory / "sky.hdr";
	std::error_code error;
	fs::create_directories(directory, error);
	const auto write = [&](std::string_view text) { std::ofstream(hdri, std::ios::binary | std::ios::trunc) << text; };
	write("first");
	const auto writeTime = fs::last_write_time(hdri, error);
	Control(!error, "the test file can be written");
	const std::wstring first = EnvironmentCacheKey(L"sky", hdri);
	Expect(EnvironmentCacheKey(L"sky", hdri) == first, "light-4: an unchanged file keeps its key");
	Expect(EnvironmentCacheKey(L"other", hdri) != first, "light-4: environments with different names have different keys");
	// The same size at another time, then another size at the same time.
	write("other");
	fs::last_write_time(hdri, writeTime + std::chrono::seconds(5), error);
	Expect(EnvironmentCacheKey(L"sky", hdri) != first, "light-4: a file replaced by one of the same size has another key");
	write("longer file");
	fs::last_write_time(hdri, writeTime, error);
	Control(!error, "the test file's time can be set");
	Expect(EnvironmentCacheKey(L"sky", hdri) != first, "light-4: a file replaced by one of another size has another key");
	fs::remove_all(directory, error);
}

void ShadeInterfaceWithoutLightGrid() {
	org::modules::DefaultShaderInterfaceService service;
	br::render::RegisterBrCLodShaderInterfaces(service);
	const auto* shade = service.FindInterface(org::clod::kShaderInterfaceMaterialShade);
	Control(shade != nullptr, "the material shade interface is registered");
	if (!shade) return;
	int grid = 0;
	bool lightsRequired = false;
	for (const auto& resource : shade->resources) {
		const std::string_view name = resource.name;
		if (name == Builtin::Light::GridCells || name == Builtin::Light::GridIndices) {
			++grid;
			Expect(resource.optional, "light-5: the light grid is optional: only clustered lighting registers it");
		}
		if (name == Builtin::Light::InfoBuffer) lightsRequired = !resource.optional;
	}
	Expect(grid == 2, "light-5: the interface still lists both grid buffers, for a graph that has them");
	Control(lightsRequired, "the light table, which every graph has, is required");
}

} // namespace light_values_test

int main() {
	light_values_test::FrameValuesFollowTheTables();
	light_values_test::ReplacedEnvironmentGetsNewNames();
	light_values_test::ShadeInterfaceWithoutLightGrid();
	return light_values_test::g_result;
}
