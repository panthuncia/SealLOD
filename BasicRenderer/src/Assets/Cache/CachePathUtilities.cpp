#include <BasicRenderer/Assets/CachePaths.h>
#include <ORGClusterLOD/DefaultCLodSettings.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <shared_mutex>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <vector>

#include <windows.h>

// The cache root and path helpers are CLod's (ORGClusterLOD/CachePaths.h); the source-path identity and the environment
// variables below are BasicRenderer's.

namespace {
std::filesystem::path EnvironmentCacheRoot()
{
	const DWORD length = ::GetEnvironmentVariableA("SARP_CACHE_ROOT", nullptr, 0);
	if (length > 1) {
		std::vector<char> root(length);
		if (::GetEnvironmentVariableA("SARP_CACHE_ROOT", root.data(), length) != 0) return std::filesystem::path(root.data());
	}
	return {};
}

std::filesystem::path EnvironmentAssetSettingsPath()
{
	char* value = nullptr;
	std::size_t length = 0;
	if (_dupenv_s(&value, &length, "SARP_ASSET_SETTINGS_CONFIG") != 0) return {};
	const std::unique_ptr<char, decltype(&std::free)> owned(value, &std::free);
	return length > 1 ? std::filesystem::path(owned.get()) : std::filesystem::path();
}

std::filesystem::path RemapBuildOutputAssetPath(const std::filesystem::path& canonicalPath)
{
	std::vector<std::filesystem::path> parts;
	for (const auto& part : canonicalPath) {
		parts.push_back(part);
	}

	for (std::size_t outIndex = 0; outIndex < parts.size(); ++outIndex) {
		if (parts[outIndex] != "out" || outIndex == 0u) {
			continue;
		}
		for (std::size_t assetRootIndex = outIndex + 1u; assetRootIndex < parts.size(); ++assetRootIndex) {
			if (parts[assetRootIndex] != "models" && parts[assetRootIndex] != "textures") {
				continue;
			}

			std::filesystem::path sourceRoot;
			for (std::size_t i = 0; i < outIndex; ++i) {
				sourceRoot /= parts[i];
			}
			std::filesystem::path candidate = sourceRoot;
			for (std::size_t i = assetRootIndex; i < parts.size(); ++i) {
				candidate /= parts[i];
			}

			std::error_code ec;
			if (std::filesystem::exists(candidate, ec)) {
				return candidate;
			}
		}
	}
	return canonicalPath;
}
}

namespace br {

bool InstallCLodHostPaths() noexcept {
	org::clod::SetCacheRootProvider(&EnvironmentCacheRoot);
	org::clod::SetAssetSettingsPathProvider(&EnvironmentAssetSettingsPath);
	return true;
}

} // namespace br

std::string NormalizeCacheSourcePath(const std::string& path) {
	if (path.empty()) return path;

	constexpr std::string_view sarpNifScheme = "sarp-nif://";
	if (path.size() >= sarpNifScheme.size() &&
		std::equal(sarpNifScheme.begin(), sarpNifScheme.end(), path.begin(), [](char a, char b) {
			return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
		})) {
		std::string normalized = "sarp-nif://";
		normalized.reserve(path.size());
		for (std::size_t i = sarpNifScheme.size(); i < path.size(); ++i) {
			const char ch = path[i] == '\\' ? '/' : path[i];
			normalized.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
		}
		return normalized;
	}

	std::error_code ec;
	const std::filesystem::path source(path);
	std::filesystem::path canonical;
	// A relative path here is a game path, which does not exist beneath the working
	// directory, so only its directories can affect the result. Canonicalizing walks every
	// component through the filesystem; thousands of textures share a few hundred folders.
	if (source.is_relative() && source.has_parent_path() && source.has_filename() &&
		source.filename() != "." && source.filename() != "..") {
		static std::shared_mutex parentsMutex;
		static std::unordered_map<std::wstring, std::filesystem::path> parents;
		const auto parent = source.parent_path();
		{
			std::shared_lock lock(parentsMutex);
			if (const auto known = parents.find(parent.native()); known != parents.end()) canonical = known->second;
		}
		if (canonical.empty()) {
			canonical = std::filesystem::weakly_canonical(parent, ec);
			if (ec) return path;
			std::unique_lock lock(parentsMutex);
			parents.insert_or_assign(parent.native(), canonical);
		}
		canonical /= source.filename();
	} else {
		canonical = std::filesystem::weakly_canonical(source, ec);
		if (ec) return path; // if canonicalisation fails, use original
	}
	try {
		return RemapBuildOutputAssetPath(canonical).generic_string(); // forward-slash, absolute
	}
	catch (const std::system_error&) {
		return path; // the working directory has characters the system code page lacks
	}
}
