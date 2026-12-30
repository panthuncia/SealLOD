#pragma once

// Common output type for the geometry-extraction + CLod-cache-building phase
// of all asset loaders.  This struct contains everything needed to
// either (a) save a CLod cache on disk (headless CLI tool) or (b) proceed to
// GPU Mesh creation (renderer).

#include <optional>
#include <memory>
#include <string>
#include <vector>

#include <BasicRenderer/Assets/Import/CLodCacheLoader.h>
#include <BasicRenderer/Assets/Import/RenderablePrototypeGeometry.h>
#include "BasicRenderer/Assets/MaterialDescription.h"
#include "BasicRenderer/Assets/Geometry/Mesh.h"
#include <BasicRenderer/Assets/ClusterLODTypes.h>

struct MeshPreprocessResult {
	MeshIngestBuilder ingest;
	org::clod::CLodCacheLoader::MeshCacheIdentity cacheIdentity;
	std::string sourcePrimPath;
	std::string materialPath;
	MaterialDescription cachedMaterial;
	std::optional<org::clod::ClusterLODPrebuiltData> prebuiltData;
	std::shared_ptr<const org::clod::ClusterLODPrebuildArtifacts> transientArtifacts;
	br::import::RenderablePrototypeGeometry prototypeGeometry;
	bool forceDoubleSidedPreview = false;
	bool geometricDisplacementOptIn = false;
	ObjectSurfaceSamplingMode objectSurfaceSamplingMode = ObjectSurfaceSamplingMode::None;
	bool objectSurfaceUseTriplanarProjection = false;
	bool objectSurfaceUseTripleTapStochastic = false;
	bool clodCacheHit = false;
	bool clodCacheBuilt = false;
	bool clodCacheSkippedBuild = false;
	float objectSurfaceTexelDensity = 1.0f;
	bool objectAtlasBakedHeight = false;
	std::uint32_t objectAtlasHeightUvSetIndex = 0;
	std::uint32_t objectAtlasWidth = 0;
	std::uint32_t objectAtlasHeight = 0;
	float objectAtlasTexelsPerUnit = 1.0f;
	float objectAtlasBlendWidthObjectUnits = 8.0f;
	float objectAtlasDisplacementMin = -0.5f;
	float objectAtlasDisplacementMax = 0.5f;
	std::vector<std::uint32_t> objectAtlasTriangleMaterialIndices;
	std::vector<std::string> objectAtlasSourceMaterialNames;
	std::vector<MaterialDescription> objectAtlasSourceMaterials;
	std::shared_ptr<const Mesh::ObjectReyesAtlasBakeData> objectAtlasSharedBakeData;

	// Whether an assembly can name the mesh as a part: its entry is in the cache.
	[[nodiscard]] bool HasPartEntry() const { return prebuiltData && prebuiltData->cacheSource.contentHash != 0u; }

	MeshPreprocessResult(
		MeshIngestBuilder&& ingestData,
		org::clod::CLodCacheLoader::MeshCacheIdentity&& identity,
		std::optional<org::clod::ClusterLODPrebuiltData>&& prebuilt,
		bool forceDoubleSidedPreviewMaterial = false,
		br::import::RenderablePrototypeGeometry prototype = {})
		: ingest(std::move(ingestData))
		, cacheIdentity(std::move(identity))
		, prebuiltData(std::move(prebuilt))
		, prototypeGeometry(std::move(prototype))
		, forceDoubleSidedPreview(forceDoubleSidedPreviewMaterial) {
	}
};
