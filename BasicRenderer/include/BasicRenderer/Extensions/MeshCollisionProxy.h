#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

class Mesh;

namespace br::extensions {

// A decimated copy of an imported mesh's geometry with its skin weights, for a plugin that collides with the mesh on the
// GPU (strand hair's mesh colliders). A mesh keeps no CPU geometry after upload, so the copy is made at import, from the
// source vertices and indices before they are moved to the GPU, and only for the sources a plugin asked for: off by
// default, nothing is kept or read for any other mesh.
//
// Positions are the mesh's own (bind pose, mesh space). Skin influences are the source's first four, renormalized: joint
// indices into the mesh's skeleton (the skin's joint order, as the bone palette is), zero weights for a static mesh.
struct MeshCollisionProxy {
    std::vector<std::array<float, 3>> positions;
    std::vector<std::uint32_t> indices; // triangles, three per
    std::vector<std::array<std::uint32_t, 4>> joints; // parallel to positions; empty for a static mesh
    std::vector<std::array<float, 4>> weights;        // parallel to joints
    std::uint32_t sourceVertexCount = 0u;
    std::uint32_t sourceTriangleCount = 0u;
    float simplifyError = 0.0f; // meshopt_simplify's relative error of the decimation (0: not decimated)
    std::string sourcePath;     // the file it was imported from
};

// Ask that every mesh imported from now on whose source path contains `sourcePathPart` (case-insensitive, either slash)
// keeps a collision proxy of at most `maxTriangles` triangles (0 removes the request). A request is per source and not per
// scene entity because the mesh does not belong to one: every entity made from the source draws the same mesh, and the
// import runs before any entity exists. A plugin then finds the proxy of an entity's meshes with FindMeshCollisionProxy.
//
// Covered: glTF imports, whether the mesh's cluster LOD data comes from the cache or is built (on a cache hit the source
// geometry is read only to make the proxy, then dropped). Not covered: a scene loaded from its scene cache alone
// (.brscene.json), which has no source geometry to read. Thread-safe.
void RequestMeshCollisionProxies(std::string sourcePathPart, std::uint32_t maxTriangles);

// The triangle budget asked for a source path: the largest request it matches, 0 for none. For importers.
std::uint32_t MeshCollisionProxyRequest(std::string_view sourcePath);

// Makes a proxy from interleaved source vertices (position as three floats at byte 0 of each `vertexStride`), the skinning
// vertices (`skinningStride` bytes each, or none: the renderer's skinning layout, position, normal, then joints and weights
// as eight uint32 and eight floats) and triangle indices, welded by position and decimated with meshopt_simplify toward
// `maxTriangles` (it stops early where going on would open the surface). For importers, before MeshIngestBuilder::Build.
std::shared_ptr<const MeshCollisionProxy> MakeMeshCollisionProxy(const std::byte* vertices, std::size_t vertexCount, std::size_t vertexStride,
    const std::byte* skinningVertices, std::size_t skinningStride, const std::uint32_t* indices, std::size_t indexCount,
    std::uint32_t maxTriangles, std::string_view sourcePath);

// Keeps `proxy` for `mesh` (importers, when the mesh is built). Thread-safe.
void AttachMeshCollisionProxy(const std::shared_ptr<Mesh>& mesh, std::shared_ptr<const MeshCollisionProxy> proxy);

// The proxy kept for a mesh, or null. Thread-safe.
std::shared_ptr<const MeshCollisionProxy> FindMeshCollisionProxy(const std::shared_ptr<Mesh>& mesh);

// Every proxy kept for a live mesh imported from a source whose path contains sourcePathPart (as the request matches),
// each once: for a plugin that needs a model's geometry before any entity of it is placed (strand hair's scalp at load).
// Thread-safe.
std::vector<std::shared_ptr<const MeshCollisionProxy>> FindMeshCollisionProxies(std::string_view sourcePathPart);

} // namespace br::extensions
