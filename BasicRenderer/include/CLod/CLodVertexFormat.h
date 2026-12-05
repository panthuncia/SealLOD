#pragma once

// The interleaved vertex CLod's builder reads (clod::MeshIngest, BuildClusterLODArtifactsFromGeometry): which attributes a
// vertex carries, as bits of the builder's vertex flags, and where each one sits. BasicRenderer's VertexFlags
// (BasicRenderer/Scene/VertexFlags.h) are defined from these bits, and its MeshVertexLayout computes the same offsets.

#include <cstdint>

namespace clod {

inline constexpr std::uint32_t kVertexColors = 1u << 0;
inline constexpr std::uint32_t kVertexNormals = 1u << 1;
inline constexpr std::uint32_t kVertexTexcoords = 1u << 2;
inline constexpr std::uint32_t kVertexSkinned = 1u << 3;
inline constexpr std::uint32_t kVertexTangents = 1u << 4;

// Position (float3) and normal (float3) always, then the tangent (float4), texcoord (float2) and colour (float3) the flags
// name, in that order.
namespace VertexLayout {

inline constexpr std::uint32_t PositionOffset = 0u;
inline constexpr std::uint32_t PositionSize = 12u;
inline constexpr std::uint32_t NormalOffset = PositionOffset + PositionSize;
inline constexpr std::uint32_t NormalSize = 12u;
inline constexpr std::uint32_t BaseVertexSize = NormalOffset + NormalSize;
inline constexpr std::uint32_t TangentSize = 16u;
inline constexpr std::uint32_t TexcoordSize = 8u;
inline constexpr std::uint32_t ColorSize = 12u;
inline constexpr std::uint32_t MaxVertexSize = BaseVertexSize + TangentSize + TexcoordSize + ColorSize;

inline constexpr bool HasTexcoords(std::uint32_t flags) noexcept {
	return (flags & kVertexTexcoords) != 0u;
}

inline constexpr bool HasColors(std::uint32_t flags) noexcept {
	return (flags & kVertexColors) != 0u;
}

inline constexpr bool HasTangents(std::uint32_t flags) noexcept {
	return (flags & kVertexTangents) != 0u;
}

inline constexpr std::uint32_t TangentOffset(std::uint32_t) noexcept {
	return BaseVertexSize;
}

inline constexpr std::uint32_t TexcoordOffset(std::uint32_t flags) noexcept {
	return BaseVertexSize + (HasTangents(flags) ? TangentSize : 0u);
}

inline constexpr std::uint32_t ColorOffset(std::uint32_t flags) noexcept {
	return TexcoordOffset(flags) + (HasTexcoords(flags) ? TexcoordSize : 0u);
}

inline constexpr std::uint32_t VertexSize(std::uint32_t flags) noexcept {
	return BaseVertexSize
		+ (HasTangents(flags) ? TangentSize : 0u)
		+ (HasTexcoords(flags) ? TexcoordSize : 0u)
		+ (HasColors(flags) ? ColorSize : 0u);
}

} // namespace VertexLayout

} // namespace clod
