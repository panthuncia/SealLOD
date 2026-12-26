#pragma once

#include <functional>
#include <memory>
#include <vector>

#include "BasicRenderer/Assets/Material.h"
#include "BasicRenderer/Pipeline/MeshDrawWorkload.h"
#include "BasicRenderer/Extensions/Buffers/BufferView.h"

namespace br::render {

// What one mesh instance holds in the material and mesh stores while it is resident, shared by the scene's instance and the
// renderer's copies of it. SceneRenderableResidencyService::HoldMaterialUse makes it, and gives everything in it back once, when
// the last of them has let go and no frame draws with it any more.
struct MeshMaterialUse {
    std::shared_ptr<Material> material;
    unsigned int materialRow = 0;
    MaterialRasterFlags rasterFlags = MaterialRasterFlagsNone;
    std::unique_ptr<org::BufferView> overrideRow; // null: the instance draws with its mesh's own row
    // The draws the scene counted for the instance (Scene::CountDraws), and what takes them off again.
    std::vector<DrawWorkloadKey> countedDraws;
    std::function<void(const MeshMaterialUse&)> releaseDraws;
};

} // namespace br::render
