#pragma once

#include <DirectXMath.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <ORGClusterLOD/CLodSourceTypes.h>

class Material;

// CLod's UV set type (ORGClusterLOD/CLodSourceTypes.h): the builder takes a mesh's UV sets as they are.
using MeshUvSetData = org::clod::AttributeSetData;

struct MeshData {
    std::vector<float> positions;
    std::vector<float> normals;
    std::vector<DirectX::XMFLOAT4> tangents;
    std::vector<DirectX::XMFLOAT3> colors;
    std::vector<uint32_t> indices;
    std::vector<MeshUvSetData> uvSets;
    std::vector<uint32_t> joints;
    std::vector<float> weights;
    std::shared_ptr<Material> material;
    unsigned int flags = 0;
	int skinIndex = -1;
};
