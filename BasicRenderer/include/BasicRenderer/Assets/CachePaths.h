#pragma once

// The cache root and path helpers. The root is CLod's (ORGClusterLOD/CachePaths.h): BasicRenderer keeps its texture, shader and
// environment caches under the same root, and names the helpers here without the org::clod:: prefix.

#include <string>

#include <ORGClusterLOD/CachePaths.h>

using org::clod::BuildCacheFilePath;
using org::clod::BuildCacheFilePathUnder;
using org::clod::GetCacheFilePath;
using org::clod::GetCacheFilePathUnder;
using org::clod::GetCacheRootPath;
using org::clod::GetSceneCacheRoot;
using org::clod::s2ws;
using org::clod::SetCacheRootPath;
using org::clod::SetSceneCacheRoot;
using org::clod::ws2s;

/// Canonicalise a file path so that cache identities hash identically
/// regardless of whether the caller supplied a relative or absolute path.
/// Returns weakly_canonical().generic_string(), which uses forward slashes
/// and resolves .., symlinks, etc.
std::string NormalizeCacheSourcePath(const std::string& path);

namespace br {

// Gives CLod the paths the environment names: the cache root (SARP_CACHE_ROOT) and the per-asset settings file
// (SARP_ASSET_SETTINGS_CONFIG). CLod asks for each once, on first use. Idempotent. Defined in CachePathUtilities.cpp.
bool InstallCLodHostPaths() noexcept;

namespace detail {
// Every translation unit that includes this header installs them while it is initialized, so no executable that uses the caches
// needs explicit set-up (InstallCLodHostServices, ClusterLODTypes.h, installs them too).
[[maybe_unused]] static const bool g_clodHostPathsInstalled = InstallCLodHostPaths();
} // namespace detail

} // namespace br
