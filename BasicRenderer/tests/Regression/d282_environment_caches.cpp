// RemoveSupersededEnvironmentCaches: an environment's cached cubemaps of another copy of its HDRI, and those of older file names,
// are deleted. The current ones and other environments' stay.
// Returns 0 pass, 1 bug, 2 broken setup.
#include "pch.h"

#include "Lighting/Environment/EnvironmentManager.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

int main() {
	namespace fs = std::filesystem;
	const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
	const fs::path directory = fs::temp_directory_path() / ("environment_caches_" + std::to_string(stamp));
	std::error_code error;
	fs::create_directories(directory, error);
	const wchar_t* const kept[] = {
		L"sky_100_200_environment.dds", L"sky_100_200_environment_bc6h.dds", L"sky_100_200_prefiltered_hdr2_2048_bc6h.dds",
		L"sky_100_200_prefiltered_hdr2_2048_bc6h.rgba16f.dds", // being written
		L"sky_dusk_100_300_environment.dds", L"sky_dusk_environment.dds", L"sky2_100_300_environment.dds", L"sky_notes.txt",
	};
	const wchar_t* const removed[] = {
		L"sky_100_300_environment.dds", L"sky_100_300_environment_bc6h.dds", L"sky_100_300_prefiltered_hdr2_2048_bc6h.dds", // another copy
		L"sky_environment.dds", L"sky_environment_bc6h.dds", L"sky_prefiltered_hdr2_2048_bc6h.dds",						   // no copy named
		L"sky_100_200_prefiltered_hdr_2048_bc6h.dds", L"sky_prefiltered_2048_bc6h.dds",									   // older prefilters
	};
	for (const wchar_t* name : kept) std::ofstream(directory / name) << "x";
	for (const wchar_t* name : removed) std::ofstream(directory / name) << "x";
	if (!fs::exists(directory / kept[0]) || !fs::exists(directory / removed[0])) {
		std::printf("BROKEN: the test files cannot be written\n");
		return 2;
	}

	RemoveSupersededEnvironmentCaches(directory, L"sky", L"sky_100_200");
	int result = 0;
	for (const wchar_t* name : kept) {
		if (!fs::exists(directory / name)) std::printf("BUG '%ls' was deleted\n", name), result = 1;
	}
	for (const wchar_t* name : removed) {
		if (fs::exists(directory / name)) std::printf("BUG '%ls' is still there\n", name), result = 1;
	}
	fs::remove_all(directory, error);
	return result;
}
