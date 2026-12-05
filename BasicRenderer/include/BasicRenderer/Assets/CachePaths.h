#pragma once

// The cache root and path helpers. The root is CLod's (CLod/CachePaths.h): BasicRenderer keeps its texture, shader and
// environment caches under the same root, and names the helpers here without the clod:: prefix.

#include <string>

#include <CLod/CachePaths.h>

using clod::BuildCacheFilePath;
using clod::BuildCacheFilePathUnder;
using clod::GetCacheFilePath;
using clod::GetCacheFilePathUnder;
using clod::GetCacheRootPath;
using clod::GetSceneCacheRoot;
using clod::s2ws;
using clod::SetCacheRootPath;
using clod::SetSceneCacheRoot;
using clod::ws2s;

/// Canonicalise a file path so that cache identities hash identically
/// regardless of whether the caller supplied a relative or absolute path.
/// Returns weakly_canonical().generic_string(), which uses forward slashes
/// and resolves .., symlinks, etc.
std::string NormalizeCacheSourcePath(const std::string& path);
