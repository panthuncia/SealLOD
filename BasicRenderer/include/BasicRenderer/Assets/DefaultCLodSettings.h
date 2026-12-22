#pragma once

// ORGClusterLOD/DefaultCLodSettings.h holds CLod's builder settings an asset gets and their hashes. This path also brings the
// BasicRenderer headers it reached before (vertex flags, mesh data, the skeleton and wind types, the collision proxy), but
// not ClusterLODTypes.h: a tool that compiles DefaultCLodSettings.cpp against the headers alone (SARP's
// SARPCLodAssetSettingsTests) must not need BasicRenderer's CLod host services, which ClusterLODTypes.h installs.

#include <ORGClusterLOD/DefaultCLodSettings.h>

#include <BasicRenderer/Scene/VertexFlags.h>
#include <BasicRenderer/Assets/MeshData.h>
#include "BasicRenderer/Scene/Animation/DynamicWindMetadata.h"
#include "BasicRenderer/Scene/Animation/SkeletonArtifact.h"
#include <BasicRenderer/Extensions/MeshCollisionProxy.h>
