#include <BasicRenderer/Extensions/MeshCollisionProxy.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <mutex>
#include <unordered_map>

#include <meshoptimizer.h>

#include "BasicRenderer/Assets/Geometry/Mesh.h"

namespace br::extensions {

namespace {

struct ProxyEntry {
    std::weak_ptr<Mesh> mesh;
    std::shared_ptr<const MeshCollisionProxy> proxy;
};

std::mutex g_mutex;
std::vector<std::pair<std::string, std::uint32_t>> g_requests;
std::unordered_map<const Mesh*, ProxyEntry> g_proxies;

std::string NormalizePath(std::string_view path)
{
    std::string out(path);
    for (char& c : out) {
        c = c == '\\' ? '/' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

} // namespace

void RequestMeshCollisionProxies(std::string sourcePathPart, std::uint32_t maxTriangles)
{
    const std::lock_guard lock(g_mutex);
    const std::string key = NormalizePath(sourcePathPart);
    std::erase_if(g_requests, [&](const auto& request) { return request.first == key; });
    if (maxTriangles != 0u && !key.empty()) {
        g_requests.emplace_back(key, maxTriangles);
    }
}

std::uint32_t MeshCollisionProxyRequest(std::string_view sourcePath)
{
    const std::lock_guard lock(g_mutex);
    if (g_requests.empty()) {
        return 0u;
    }
    const std::string path = NormalizePath(sourcePath);
    std::uint32_t budget = 0u;
    for (const auto& [part, triangles] : g_requests) {
        if (path.find(part) != std::string::npos) {
            budget = std::max(budget, triangles);
        }
    }
    return budget;
}

std::shared_ptr<const MeshCollisionProxy> MakeMeshCollisionProxy(const std::byte* vertices, std::size_t vertexCount, std::size_t vertexStride,
    const std::byte* skinningVertices, std::size_t skinningStride, const std::uint32_t* indices, std::size_t indexCount,
    std::uint32_t maxTriangles, std::string_view sourcePath)
{
    if (vertices == nullptr || vertexCount == 0u || indices == nullptr || indexCount < 3u || vertexStride < 12u) {
        return nullptr;
    }
    auto proxy = std::make_shared<MeshCollisionProxy>();
    proxy->sourceVertexCount = static_cast<std::uint32_t>(vertexCount);
    proxy->sourceTriangleCount = static_cast<std::uint32_t>(indexCount / 3u);
    proxy->sourcePath = std::string(sourcePath);

    std::vector<float> positions(vertexCount * 3u);
    for (std::size_t v = 0u; v < vertexCount; ++v) {
        std::memcpy(&positions[3u * v], vertices + v * vertexStride, sizeof(float) * 3u);
    }
    // Source vertices are split at UV and normal seams: weld by position first, so that the decimation and the proxy's
    // adjacency see one surface (meshopt_generateVertexRemap over positions alone).
    std::vector<std::uint32_t> remap(vertexCount);
    const std::size_t unique = meshopt_generateVertexRemap(remap.data(), indices, indexCount, positions.data(), vertexCount, sizeof(float) * 3u);
    std::vector<std::uint32_t> welded(indexCount);
    meshopt_remapIndexBuffer(welded.data(), indices, indexCount, remap.data());
    // Triangles that welding collapses (a pole's ring of one point) are left out.
    std::size_t kept = 0u;
    for (std::size_t t = 0u; t + 2u < welded.size(); t += 3u) {
        const std::uint32_t a = welded[t], b = welded[t + 1u], c = welded[t + 2u];
        if (a == b || b == c || c == a) continue;
        welded[kept++] = a;
        welded[kept++] = b;
        welded[kept++] = c;
    }
    welded.resize(kept);
    if (welded.empty()) {
        return nullptr;
    }
    std::vector<float> weldedPositions(unique * 3u);
    meshopt_remapVertexBuffer(weldedPositions.data(), positions.data(), vertexCount, sizeof(float) * 3u, remap.data());

    // Skin influences: the strongest four of the source's eight, renormalized; welded vertices take the first source's.
    std::vector<std::array<std::uint32_t, 4>> joints;
    std::vector<std::array<float, 4>> weights;
    const std::size_t influencesOffset = sizeof(float) * 6u;
    if (skinningVertices != nullptr && skinningStride >= influencesOffset + sizeof(std::uint32_t) * 8u + sizeof(float) * 8u) {
        joints.assign(unique, {});
        weights.assign(unique, {});
        std::vector<bool> filled(unique, false);
        for (std::size_t v = 0u; v < vertexCount; ++v) {
            const std::uint32_t target = remap[v];
            if (target >= unique || filled[target]) continue;
            filled[target] = true;
            std::uint32_t sourceJoints[8];
            float sourceWeights[8];
            std::memcpy(sourceJoints, skinningVertices + v * skinningStride + influencesOffset, sizeof(sourceJoints));
            std::memcpy(sourceWeights, skinningVertices + v * skinningStride + influencesOffset + sizeof(sourceJoints), sizeof(sourceWeights));
            std::array<int, 8> order{ 0, 1, 2, 3, 4, 5, 6, 7 };
            std::sort(order.begin(), order.end(), [&](int a, int b) { return sourceWeights[a] > sourceWeights[b]; });
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) {
                joints[target][k] = sourceJoints[order[k]];
                weights[target][k] = std::max(sourceWeights[order[k]], 0.0f);
                sum += weights[target][k];
            }
            if (sum > 0.0f) {
                for (float& w : weights[target]) w /= sum;
            } else {
                weights[target] = { 1.0f, 0.0f, 0.0f, 0.0f };
            }
        }
    }

    // Decimate (meshopt_simplify keeps the welded topology's borders; the error bound is loose, the triangle target rules).
    std::vector<std::uint32_t> simplified(welded.size());
    std::size_t simplifiedCount = welded.size();
    const std::size_t targetIndices = std::min<std::size_t>(welded.size(), static_cast<std::size_t>(maxTriangles) * 3u);
    if (targetIndices < welded.size()) {
        float error = 0.0f;
        // (Not meshopt_simplifySloppy when the target is missed: it does not keep the surface closed, which the sign needs.)
        simplifiedCount = meshopt_simplify(simplified.data(), welded.data(), welded.size(), weldedPositions.data(), unique,
            sizeof(float) * 3u, targetIndices, 1.0f, 0u, &error);
        proxy->simplifyError = error;
    } else {
        simplified = welded;
    }
    simplified.resize(simplifiedCount);

    // Keep only the vertices the triangles use.
    std::vector<std::uint32_t> compact(unique, ~0u);
    proxy->indices.reserve(simplified.size());
    for (const std::uint32_t index : simplified) {
        if (compact[index] == ~0u) {
            compact[index] = static_cast<std::uint32_t>(proxy->positions.size());
            proxy->positions.push_back({ weldedPositions[3u * index], weldedPositions[3u * index + 1u], weldedPositions[3u * index + 2u] });
            if (!joints.empty()) {
                proxy->joints.push_back(joints[index]);
                proxy->weights.push_back(weights[index]);
            }
        }
        proxy->indices.push_back(compact[index]);
    }
    return proxy;
}

void AttachMeshCollisionProxy(const std::shared_ptr<Mesh>& mesh, std::shared_ptr<const MeshCollisionProxy> proxy)
{
    if (!mesh || !proxy) return;
    const std::lock_guard lock(g_mutex);
    std::erase_if(g_proxies, [](const auto& entry) { return entry.second.mesh.expired(); });
    g_proxies[mesh.get()] = ProxyEntry{ mesh, std::move(proxy) };
}

std::shared_ptr<const MeshCollisionProxy> FindMeshCollisionProxy(const std::shared_ptr<Mesh>& mesh)
{
    if (!mesh) return nullptr;
    const std::lock_guard lock(g_mutex);
    const auto found = g_proxies.find(mesh.get());
    if (found == g_proxies.end() || found->second.mesh.lock() != mesh) return nullptr;
    return found->second.proxy;
}

std::vector<std::shared_ptr<const MeshCollisionProxy>> FindMeshCollisionProxies(std::string_view sourcePathPart)
{
    const std::string part = NormalizePath(sourcePathPart);
    std::vector<std::shared_ptr<const MeshCollisionProxy>> found;
    const std::lock_guard lock(g_mutex);
    for (const auto& [mesh, entry] : g_proxies) {
        if (entry.mesh.expired() || NormalizePath(entry.proxy->sourcePath).find(part) == std::string::npos) continue;
        if (std::ranges::find(found, entry.proxy) == found.end()) found.push_back(entry.proxy);
    }
    return found;
}

} // namespace br::extensions
