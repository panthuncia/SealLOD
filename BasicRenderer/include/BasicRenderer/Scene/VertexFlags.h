#pragma once

#include <ORGClusterLOD/CLodVertexFormat.h>

// The vertex attributes a mesh carries. They are CLod's build-input bits (ORGClusterLOD/CLodVertexFormat.h), so a mesh's flags go to
// the cluster LOD builder unchanged.
enum VertexFlags {
    VERTEX_COLORS = org::clod::kVertexColors,
    VERTEX_NORMALS = org::clod::kVertexNormals,
	VERTEX_TEXCOORDS = org::clod::kVertexTexcoords,
	VERTEX_SKINNED = org::clod::kVertexSkinned,
	VERTEX_TANGENTS = org::clod::kVertexTangents,
};
