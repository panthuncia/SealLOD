#pragma once

#include <algorithm>
#include <cstdint>
#include <functional>
#include <unordered_set>
#include <vector>

#include <BasicRenderer/Pipeline/DrawWorkload.h>
#include <ORGClusterLOD/Runtime/CLodGpuTypes.h>

#include "BasicRenderer/Assets/Material.h"
#include "BasicRenderer/Assets/TechniqueDescriptor.h"
#include "BasicRenderer/Assets/Geometry/Mesh.h"
#include <BuiltinRenderPasses.h>

// Where the clusters of a mesh go that draw with this material (CLOD_ROUTE_*, CLodGpuTypes.h): what the culling shaders read from the
// material record, and what puts the mesh into its draw lists below, so the two agree. 0 for a mesh CLod does not draw.
inline uint32_t MaterialRoutes(const Mesh& mesh, const Material& material) {
    if (!mesh.IsCLodMesh()) return 0u;
    const auto& technique = material.Technique();
    return (technique.alphaBlend && !technique.alphaTest ? org::clod::CLOD_ROUTE_LATE_TRANSPARENT : 0u)
        | (technique.passes.contains(Engine::Primary::ShadowMapsPass) ? 0u : org::clod::CLOD_ROUTE_NO_SHADOW_MAP);
}

inline bool ShouldSkipSourcePassForCLodAlphaBlend(const RenderPhase& pass) {
    return pass == Engine::Primary::OITAccumulationPass
        || pass == Engine::Primary::GBufferPass;
}

inline bool ShouldAddSupplementalCLodShadowWorkload(const Mesh& mesh, const RenderPhase& pass) {
    return mesh.IsCLodMesh() && pass == Engine::Primary::ShadowMapsPass;
}

// Calls `callback` for the materials an instance of the mesh draws with: `material`, or the mesh's palette when `material` is its first
// entry (an override replaces the palette).
template<class F>
void ForEachDrawnMaterial(const Mesh& mesh, const Material& material, F&& callback) {
    const auto& palette = mesh.GetMaterialPalette();
    if (palette.size() > 1u && palette.front().get() == &material) {
        for (const auto& entry : palette) callback(*entry);
    } else {
        callback(material);
    }
}

// The draw lists of a mesh: the union of what its materials need, each phase once. A CLod mesh is in one raster list, the opaque
// phase's when all its materials write depth and the transparent phase's when any does not. The culling walk takes both lists and
// sends each cluster its own way (MaterialRoutes).
template<class F>
void ForEachMeshDrawWorkload(const Mesh& mesh, const Material& material, F&& callback) {
    const bool isClodMesh = mesh.IsCLodMesh();
    const bool skinned =
        (mesh.GetGeometryInfo().vertexFlags & VertexFlags::VERTEX_SKINNED) != 0u;
    bool alphaBlend = false;
    bool alphaTest = false;
    uint32_t routes = 0u;
    std::vector<RenderPhase> passes;
    ForEachDrawnMaterial(mesh, material, [&](const Material& drawn) {
        const auto& technique = drawn.Technique();
        alphaBlend = alphaBlend || technique.alphaBlend;
        alphaTest = alphaTest || technique.alphaTest;
        routes |= MaterialRoutes(mesh, drawn);
        for (const auto& pass : technique.passes) {
            if (std::ranges::find(passes, pass) == passes.end()) passes.push_back(pass);
        }
    });
    const bool late = (routes & org::clod::CLOD_ROUTE_LATE_MASK) != 0u;

    for (const auto& pass : passes) {
        if (late && ShouldSkipSourcePassForCLodAlphaBlend(pass)) {
            continue;
        }

        callback(DrawWorkloadKey {
            .alphaBlend = alphaBlend,
            .alphaTest = alphaTest,
            .renderPhase = pass,
            .clodOnly = isClodMesh && pass == Engine::Primary::GBufferPass,
        });

        // Keep the legacy shadow path alive while the CLod shadow variant is under construction.
        // CLod shadow work is mirrored into a dedicated clodOnly workload so the future CLod VSM
        // path can come online without changing mesh pass classification again.
        if (ShouldAddSupplementalCLodShadowWorkload(mesh, pass)) {
            callback(DrawWorkloadKey {
                .alphaBlend = alphaBlend,
                .alphaTest = alphaTest,
                .renderPhase = pass,
                .clodOnly = true,
                .skinnedShadowCaster = skinned,
            });
        }
    }

    if (late) {
        callback(DrawWorkloadKey {
            .alphaBlend = alphaBlend,
            .alphaTest = alphaTest,
            .renderPhase = Engine::Primary::CLodTransparentPass,
            .clodOnly = true,
        });
    }
}

template<class F>
void ForEachMeshDrawWorkload(const Mesh& mesh, F&& callback) {
    ForEachMeshDrawWorkload(mesh, *mesh.material, std::forward<F>(callback));
}

template<class F>
void ForEachMeshRenderPhase(const Mesh& mesh, const Material& material, F&& callback) {
    std::unordered_set<RenderPhase, RenderPhase::Hasher> uniquePhases;
    ForEachMeshDrawWorkload(mesh, material, [&](const DrawWorkloadKey& workloadKey) {
        if (uniquePhases.insert(workloadKey.renderPhase).second) {
            callback(workloadKey.renderPhase);
        }
    });
}

template<class F>
void ForEachMeshRenderPhase(const Mesh& mesh, F&& callback) {
    ForEachMeshRenderPhase(mesh, *mesh.material, std::forward<F>(callback));
}
