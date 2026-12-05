#pragma once

#include <CLod/CLodVertexFormat.h>

// The vertex attributes a mesh carries. They are CLod's build-input bits (CLod/CLodVertexFormat.h), so a mesh's flags go to
// the cluster LOD builder unchanged.
enum VertexFlags {
    VERTEX_COLORS = clod::kVertexColors,
    VERTEX_NORMALS = clod::kVertexNormals,
	VERTEX_TEXCOORDS = clod::kVertexTexcoords,
	VERTEX_SKINNED = clod::kVertexSkinned,
	VERTEX_TANGENTS = clod::kVertexTangents,
};
