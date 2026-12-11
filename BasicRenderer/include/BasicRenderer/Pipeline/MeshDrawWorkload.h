#pragma once

#include <functional>
#include <unordered_set>
#include <vector>

#include <BasicRenderer/Pipeline/DrawWorkload.h>

#include "BasicRenderer/Assets/Material.h"
#include "BasicRenderer/Assets/TechniqueDescriptor.h"
#include "BasicRenderer/Assets/Geometry/Mesh.h"
#include <BuiltinRenderPasses.h>

inline bool IsAlphaBlendTechnique(const TechniqueDescriptor& technique) {
    return technique.alphaBlend;
}

inline bool IsAlphaTestTechnique(const TechniqueDescriptor& technique) {
    return technique.alphaTest;
}

inline bool ShouldSkipSourcePassForCLodAlphaBlend(const RenderPhase& pass) {
    return pass == Engine::Primary::OITAccumulationPass
        || pass == Engine::Primary::GBufferPass;
}

inline bool ShouldAddSupplementalCLodShadowWorkload(const Mesh& mesh, const RenderPhase& pass) {
    return mesh.IsCLodMesh() && pass == Engine::Primary::ShadowMapsPass;
}

template<class F>
void ForEachMeshDrawWorkload(const Mesh& mesh, const Material& material, F&& callback) {
    const auto& technique = material.Technique();
    const bool isClodMesh = mesh.IsCLodMesh();
    const bool alphaBlend = IsAlphaBlendTechnique(technique);
    const bool alphaTest = IsAlphaTestTechnique(technique);
    const bool clodAlphaBlend = isClodMesh && alphaBlend && !alphaTest;
    const bool skinned =
        (mesh.GetGeometryInfo().vertexFlags & VertexFlags::VERTEX_SKINNED) != 0u;

    for (const auto& pass : technique.passes) {
        if (clodAlphaBlend && ShouldSkipSourcePassForCLodAlphaBlend(pass)) {
            continue;
        }

        const bool clodOnly =
            isClodMesh
            && pass == Engine::Primary::GBufferPass
            && (!alphaBlend || alphaTest);
        callback(DrawWorkloadKey {
            .alphaBlend = alphaBlend,
            .alphaTest = alphaTest,
            .renderPhase = pass,
            .clodOnly = clodOnly,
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

    if (clodAlphaBlend) {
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
