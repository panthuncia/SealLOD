#pragma once

// Source data CLod's build input and cache carry that a host also uses: a mesh's named UV sets, and the reference a skinned
// assembly keeps to the skeleton the host stores beside the cache. BasicRenderer names them MeshUvSetData
// (BasicRenderer/Assets/MeshData.h) and SkeletonArtifactId / SkeletonArtifactReference
// (BasicRenderer/Scene/Animation/SkeletonArtifact.h), as aliases of these.

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include <DirectXMath.h>

namespace clod {

// One UV set of a mesh's vertices, parallel to its vertices.
struct UvSetData {
	std::string name;
	std::vector<DirectX::XMFLOAT2> values;
};

// The content digest of a skeleton the host stores. The cache stores the 32 bytes as they are.
struct SkeletonReferenceId
{
	std::array<std::uint8_t, 32> digest{};

	bool Empty() const noexcept
	{
		for (std::uint8_t byte : digest) if (byte != 0u) return false;
		return true;
	}
	std::string ToString() const
	{
		static constexpr char hex[] = "0123456789abcdef";
		std::string result(digest.size() * 2u, '0');
		for (std::size_t i = 0; i < digest.size(); ++i) {
			result[i * 2u] = hex[digest[i] >> 4u];
			result[i * 2u + 1u] = hex[digest[i] & 15u];
		}
		return result;
	}
	friend bool operator==(const SkeletonReferenceId&, const SkeletonReferenceId&) = default;
};

// A cached assembly's skeleton (ClusterLODPrebuiltData::assemblySkeletonArtifact): the host's digest, its schema version and
// joint count. CLod never reads the skeleton; on a cache hit the host checks the reference (SetSkeletonReferenceValidator in
// CLod/CLodBuildHost.h).
struct SkeletonReference
{
	SkeletonReferenceId id{};
	std::uint32_t schemaVersion = 0;
	std::uint32_t jointCount = 0;

	bool Empty() const noexcept { return id.Empty() || jointCount == 0; }
};

} // namespace clod

namespace std {
template<> struct hash<clod::SkeletonReferenceId>
{
	size_t operator()(const clod::SkeletonReferenceId& id) const noexcept
	{
		size_t result = 0;
		for (std::uint8_t byte : id.digest) result = (result * 131u) ^ byte;
		return result;
	}
};
}
