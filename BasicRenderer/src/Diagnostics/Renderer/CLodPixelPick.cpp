#include <BasicRenderer/Diagnostics/CLodPixelPick.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <format>
#include <mutex>
#include <span>
#include <sstream>
#include <vector>

#include <BasicRenderer/Assets/Geometry/Mesh.h>
#include <BasicRenderer/Assets/Material.h>
#include <BasicRenderer/Assets/MaterialDescription.h>
#include <CLod/Runtime/CLodTelemetry.h>
#include <BasicRenderer/Extensions/ShaderBuffers.h>
#include <CLod/Runtime/CLodDiagnostics.h>
#include "SlabCore/SlabKinds.h"
#include "SlabCore/SlabStorage.h"

namespace br::diagnostics {
	namespace {
		constexpr std::size_t kSurfaceRecordBytes = 32u;

		template<class T>
		bool Row(const std::vector<std::byte>* table, std::size_t index, T& out)
		{
			if (table == nullptr || (index + 1u) * sizeof(T) > table->size()) {
				return false;
			}
			std::memcpy(&out, table->data() + index * sizeof(T), sizeof(T));
			return true;
		}

		template<class T>
		bool Row(const std::shared_ptr<const std::vector<std::byte>>& table, std::size_t index, T& out)
		{
			return Row(table.get(), index, out);
		}

		void FillSource(std::uint64_t identity, std::string& name, std::string& source, std::string& prim, std::string& subset, std::shared_ptr<Mesh>& mesh)
		{
			std::scoped_lock lock(g_clodMeshSources.mutex);
			const auto known = g_clodMeshSources.meshes.find(identity);
			if (known == g_clodMeshSources.meshes.end()) {
				return;
			}
			name = known->second.name;
			source = known->second.cacheSourceIdentifier;
			prim = known->second.cachePrimPath;
			subset = known->second.cacheSubsetName;
			mesh = known->second.mesh.lock();
		}

		std::span<const std::byte> Bytes(const std::vector<std::byte>& table)
		{
			return { table.data(), table.size() };
		}

		std::span<const std::byte> Bytes(const std::shared_ptr<const std::vector<std::byte>>& table)
		{
			return table ? Bytes(*table) : std::span<const std::byte>{};
		}

		clod::CLodVisKeyTables CLodTables(const Renderer::CLodInspectionFrame& frame)
		{
			clod::CLodVisKeyTables tables;
			tables.visibleClusters = Bytes(frame.visibleClusters);
			tables.visibleClusterSideBand = Bytes(frame.visibleClusterSideBand);
			tables.reyesDiceQueue = Bytes(frame.reyesDiceQueue);
			tables.reyesPatchIndexBase = frame.reyesPatchIndexBase;
			tables.groups = Bytes(frame.groups);
			tables.meshMetadata = Bytes(frame.meshMetadata);
			tables.meshTemplates = Bytes(frame.meshTemplates);
			tables.materialRecords = Bytes(frame.perMeshes);
			return tables;
		}

		std::string Index(std::uint32_t value)
		{
			return value == kCLodPickInvalid ? std::string("-") : std::to_string(value);
		}
	}

	CLodPixelPick PickCLodPixel(const Renderer::CLodInspectionFrame& frame, std::uint32_t x, std::uint32_t y)
	{
		CLodPixelPick pick;
		pick.x = x;
		pick.y = y;
		pick.frame = frame.frame;
		if (x >= frame.width || y >= frame.height) {
			pick.error = "pixel outside the captured frame";
			return pick;
		}
		const std::size_t pixelIndex = static_cast<std::size_t>(y) * frame.width + x;

		// identity.x names the pixel's record; pixels with equal records can share one.
		const std::size_t recordIndex = pixelIndex < frame.surfaceRecordIndices.size() ? frame.surfaceRecordIndices[pixelIndex] : pixelIndex;
		if ((recordIndex + 1u) * kSurfaceRecordBytes <= frame.surfaceRecords.size()) {
			std::array<std::uint32_t, 8> words{};
			std::memcpy(words.data(), frame.surfaceRecords.data() + recordIndex * kSurfaceRecordBytes, sizeof(words));
			pick.hasRecord = true;
			pick.recordObjectId = static_cast<std::uint64_t>(words[0]) | (static_cast<std::uint64_t>(words[1]) << 32u);
			pick.recordSourceMaterialId = static_cast<std::uint64_t>(words[2]) | (static_cast<std::uint64_t>(words[3]) << 32u);
			pick.recordMaterialTableIndex = words[4];
			pick.recordSemanticFamilyAndPayload = words[5];
			pick.recordFlags = words[6];
			pick.recordDiagnosticReason = words[7];
		}

		if (pixelIndex < frame.slabHeaders.size()) {
			pick.hasSlabHeader = true;
			pick.slabHeaderBits = frame.slabHeaders[pixelIndex];
			const slab::SlabHeader header = slab::DecodeSlabHeader(pick.slabHeaderBits);
			pick.slabLayoutVersion = header.layoutVersion;
			pick.slabClosureCount = header.closureCount;
			pick.slabTemplate = header.programTemplate;
			pick.slabTier = header.tier;
			pick.slabBasisCount = header.basisCount;
			pick.slabMultipleNormals = header.multipleNormals;
			pick.slabColoredTransmission = header.coloredTransmission;
			pick.slabFuzz = header.fuzz;
			pick.slabGlint = header.glint;
			pick.slabDomain = header.domain;
			pick.slabExtensionKind = header.extensionKind;
			pick.slabWritten = header.written;
			if (slab::SlabHeaderHasCoat(header) && pixelIndex < frame.surfacePayload0.size() &&
				pixelIndex < frame.surfacePayload1.size()) {
				std::array<std::uint16_t, 8> halves{};
				std::memcpy(halves.data(), &frame.surfacePayload0[pixelIndex], 8u);
				std::memcpy(halves.data() + 4, &frame.surfacePayload1[pixelIndex], 8u);
				const slab::StoredCover cover = slab::DecodeCover(halves);
				pick.hasSlabCover = true;
				pick.coverTransmittance[0] = static_cast<float>(cover.transmittance.x);
				pick.coverTransmittance[1] = static_cast<float>(cover.transmittance.y);
				pick.coverTransmittance[2] = static_cast<float>(cover.transmittance.z);
				pick.coverCoverage = static_cast<float>(cover.coverage);
				pick.coverF0 = static_cast<float>(cover.f0);
				pick.baseRoughness = static_cast<float>(cover.baseRoughness);
				pick.baseNormal[0] = static_cast<float>(cover.baseNormal.x);
				pick.baseNormal[1] = static_cast<float>(cover.baseNormal.y);
				pick.baseNormal[2] = static_cast<float>(cover.baseNormal.z);
			}
		}

		// CLod decodes the key, its cluster, the cluster's meshes and the palette; the draw record and its template are ours.
		const clod::CLodVisKeyTables tables = CLodTables(frame);
		clod::CLodVisKeyDescription key;
		if (frame.visibility.size() >= static_cast<std::size_t>(frame.width) * frame.height) {
			key = clod::DescribeCLodVisKey(frame.visibility[pixelIndex], tables);
		}
		else {
			// Path traced: the hit the pixel watch recorded there, when the pixel was picked (SARP_RT_PIXEL_WATCH_PICK).
			const auto hit = std::ranges::find_if(frame.pathTracedHits, [&](const auto& candidate) { return candidate.x == x && candidate.y == y; });
			if (!frame.pathTraced || hit == frame.pathTracedHits.end()) {
				pick.hit = pick.hasRecord && pick.recordObjectId != 0u;
				pick.error = !frame.pathTraced ? "the frame has no visibility keys"
					: "path traced: no visibility keys, and the pixel watch recorded no hit here (SARP_RT_PIXEL_WATCH=1e30 with SARP_RT_PIXEL_WATCH_PICK at this pixel)";
				return pick;
			}
			pick.pathTracedHit = true;
			pick.pathTracedMaterialSlot = hit->materialSlot;
			pick.pathTracedMaterialDataIndex = hit->materialDataIndex;
			key.hit = true;
			key.triangle = key.keyTriangle = hit->primitive;
			key.drawRecord = hit->drawRecord;
			key.localMeshlet = hit->localMeshlet;
			key.globalGroup = hit->globalGroup;
			// Ray hits have no side band: their palette index is the slot past the draw's palette base (CLodResolveMaterialSlot).
			key.hasSideBand = true;
			key.assemblyTransform = hit->assemblyTransform;
			key.sideBandPaletteIndex = hit->materialSlot - hit->paletteBase;
		}
		pick.hit = key.hit;
		pick.depth = key.depth;
		pick.keyCluster = key.keyCluster;
		pick.keyTriangle = key.keyTriangle;
		pick.reyesPatch = key.reyesPatch;
		pick.reyesPatchIndex = key.reyesPatchIndex;
		pick.reyesDiceMaterialIndex = key.reyesDiceMaterialIndex;
		pick.reyesDiceFlags = key.reyesDiceFlags;
		pick.visibleCluster = key.visibleCluster;
		pick.triangle = key.triangle;
		pick.voxel = key.voxel;
		pick.drawRecord = key.drawRecord;
		pick.localMeshlet = key.localMeshlet;
		pick.globalGroup = key.globalGroup;
		pick.hasSideBand = key.hasSideBand;
		pick.assemblyTransform = key.assemblyTransform;
		pick.sideBandPaletteIndex = key.sideBandPaletteIndex;
		if (!key.error.empty()) {
			pick.error = key.error;
			return pick;
		}

		InstanceDrawRecordCB draw{};
		if (!Row(frame.drawRecords, pick.drawRecord, draw)) {
			pick.error = "draw record outside the published table";
			return pick;
		}
		pick.meshTemplate = draw.meshTemplateIndex;
		pick.instanceTransform = draw.instanceTransformIndex;

		PerMeshInstanceCB meshTemplate{};
		if (Row(frame.meshTemplates, draw.meshTemplateIndex, meshTemplate)) {
			pick.perMesh = meshTemplate.materialSlotBase;
			pick.paletteBase = meshTemplate.materialSlotBase;
			pick.paletteCount = meshTemplate.materialSlotCount;
		}
		PerMeshCB perMesh{};
		if (Row(frame.perMeshes, pick.perMesh, perMesh)) {
			pick.perMeshMaterialDataIndex = perMesh.materialDataIndex;
			pick.perMeshReyesEvalCompileFlagsID = perMesh.materialReyesEvalCompileFlagsID;
		}

		const clod::CLodClusterMeshDescription meshes = clod::DescribeCLodClusterMeshes(draw.meshTemplateIndex, pick.globalGroup, tables);
		pick.drawMetadata = meshes.drawMetadata;
		pick.drawMeshIdentity = meshes.drawMeshIdentity;
		pick.drawMaterialSlotCount = meshes.drawMaterialSlotCount;
		pick.partMetadata = meshes.partMetadata;
		pick.partMeshIdentity = meshes.partMeshIdentity;
		pick.partMaterialSlotCount = meshes.partMaterialSlotCount;
		pick.partVertexFlags = meshes.partVertexFlags;

		const clod::CLodMaterialResolveDescription resolve =
			clod::DescribeCLodMaterialResolve(pick.paletteBase, pick.paletteCount, pick.perMeshMaterialDataIndex, key, tables);
		pick.paletteIndexUsed = resolve.paletteIndexUsed;
		pick.resolvedMaterialDataIndex = resolve.resolvedMaterialDataIndex;
		for (const auto& entry : resolve.palette) {
			pick.palette.push_back({ entry.materialDataIndex, entry.materialEvalCompileFlagsID, entry.materialReyesEvalCompileFlagsID, entry.rasterBucketIndex });
		}

		FillSource(pick.drawMeshIdentity, pick.drawMeshName, pick.drawCacheSource, pick.drawCachePrimPath, pick.drawCacheSubset, pick.drawMesh);
		if (pick.partMeshIdentity != 0u && pick.partMeshIdentity != pick.drawMeshIdentity) {
			FillSource(pick.partMeshIdentity, pick.partMeshName, pick.partCacheSource, pick.partCachePrimPath, pick.partCacheSubset, pick.partMesh);
		}
		return pick;
	}

	std::string DescribeMaterialForPick(const Material& material)
	{
		const MaterialDescription desc = material.ToCacheDescription();
		const auto& data = material.GetData();
		std::string text = std::format("'{}' id={} slot={} srcId=0x{:016x} sampling={} displace={} [{}, {}] heightScale={}",
			desc.name, material.GetMaterialID(), data.openPBRMaterialDataIndex, desc.sourceMaterialIdentity,
			static_cast<int>(desc.objectSurfaceSamplingMode), desc.enableGeometricDisplacement ? 1 : 0,
			desc.geometricDisplacementMin, desc.geometricDisplacementMax, desc.heightMapScale);
		const auto texture = [&](const char* label, const TextureAndConstant& binding) {
			if (!binding.sourcePath.empty()) {
				text += std::format(" {}='{}'", label, binding.sourcePath);
			}
			if (!binding.uvSetName.empty()) {
				text += std::format(" {}Uv='{}'", label, binding.uvSetName);
			}
		};
		texture("base", desc.baseColor);
		texture("normal", desc.normal);
		texture("height", desc.heightMap);
		if (!desc.staticTextureOverrideSourceName.empty()) {
			text += std::format(" overrideName='{}'", desc.staticTextureOverrideSourceName);
		}
		return text;
	}

	std::string FormatCLodPixelPick(const CLodPixelPick& pick)
	{
		std::ostringstream out;
		out << std::format("pixel ({}, {}) frame {}\n", pick.x, pick.y, pick.frame);
		if (pick.hasRecord) {
			out << std::format("record: object=0x{:016x} sourceMaterial=0x{:016x} materialTable={} family/payload=0x{:08x} flags=0x{:08x} reason={}\n",
				pick.recordObjectId, pick.recordSourceMaterialId, Index(pick.recordMaterialTableIndex), pick.recordSemanticFamilyAndPayload,
				pick.recordFlags, pick.recordDiagnosticReason);
		}
		if (pick.hasSlabHeader) {
			if (pick.slabHeaderBits == 0u) {
				out << "slab: none (background, or a pixel no surface writer wrote)\n";
			} else {
				out << std::format("slab: header=0x{:08x} layout={} closures={} template={} tier={} bases={} multipleNormals={} coloredTransmission={} fuzz={} glint={} domain={} written={}\n",
					pick.slabHeaderBits, pick.slabLayoutVersion, pick.slabClosureCount, pick.slabTemplate, pick.slabTier, pick.slabBasisCount,
					pick.slabMultipleNormals ? 1 : 0, pick.slabColoredTransmission ? 1 : 0, pick.slabFuzz ? 1 : 0, pick.slabGlint ? 1 : 0, pick.slabDomain ? 1 : 0, pick.slabWritten ? 1 : 0);
				if (pick.slabExtensionKind != 0u) {
					std::string_view name = "unregistered";
					for (const slab::ClosureKindModel* kind : slab::ClosureKinds()) {
						if (std::uint32_t(kind->Id()) == pick.slabExtensionKind) name = kind->Name();
					}
					out << std::format("slab: extension kind {} ({}): closure 0 is that registered kind\n", pick.slabExtensionKind, name);
				}
			}
			if (pick.hasSlabCover) {
				out << std::format("  cover: T=({:.4f}, {:.4f}, {:.4f}) coverage={:.4f} f0={:.4f} baseRoughness={:.4f} baseNormal=({:.4f}, {:.4f}, {:.4f})\n",
					pick.coverTransmittance[0], pick.coverTransmittance[1], pick.coverTransmittance[2], pick.coverCoverage, pick.coverF0,
					pick.baseRoughness, pick.baseNormal[0], pick.baseNormal[1], pick.baseNormal[2]);
			}
		}
		if (!pick.hit || (pick.visibleCluster == kCLodPickInvalid && !pick.pathTracedHit)) {
			out << (pick.hit ? "" : "no hit: ") << pick.error << "\n";
			return out.str();
		}
		if (pick.pathTracedHit) {
			out << std::format("path traced hit: draw {} meshlet {} group {} triangle {} transform {} palette index {} -> slot {} materialData {}\n",
				Index(pick.drawRecord), pick.localMeshlet, Index(pick.globalGroup), pick.triangle, Index(pick.assemblyTransform),
				Index(pick.sideBandPaletteIndex), Index(pick.pathTracedMaterialSlot), Index(pick.pathTracedMaterialDataIndex));
		}
		else {
			out << std::format("key: depth={} cluster={} triangle={}{}\n", pick.depth, pick.keyCluster, pick.keyTriangle,
				pick.reyesPatch ? std::format(" (Reyes patch {} -> cluster {}, dice material {}, dice flags 0x{:x})", pick.reyesPatchIndex,
					pick.visibleCluster, Index(pick.reyesDiceMaterialIndex), pick.reyesDiceFlags) : std::string());
			out << std::format("cluster {}: draw {} meshlet {} group {} voxel={} sideBand=({}, {})\n", Index(pick.visibleCluster), Index(pick.drawRecord),
				pick.localMeshlet, Index(pick.globalGroup), pick.voxel ? 1 : 0, Index(pick.assemblyTransform), Index(pick.sideBandPaletteIndex));
		}
		out << std::format("draw: template {} transform {} perMesh {} perMeshMaterial {} palette base={} count={}\n",
			Index(pick.meshTemplate), Index(pick.instanceTransform), Index(pick.perMesh), Index(pick.perMeshMaterialDataIndex),
			pick.paletteBase, pick.paletteCount);
		out << std::format("draw mesh: '{}' identity=0x{:016x} metadata {} materialSlots={} cache='{}' prim='{}' subset='{}'\n", pick.drawMeshName,
			pick.drawMeshIdentity, Index(pick.drawMetadata), pick.drawMaterialSlotCount, pick.drawCacheSource, pick.drawCachePrimPath, pick.drawCacheSubset);
		if (pick.partMetadata != pick.drawMetadata) {
			out << std::format("part mesh: '{}' identity=0x{:016x} metadata {} materialSlots={} vertexFlags=0x{:X} cache='{}' prim='{}' subset='{}'\n",
				pick.partMeshName, pick.partMeshIdentity, Index(pick.partMetadata), pick.partMaterialSlotCount, pick.partVertexFlags,
				pick.partCacheSource, pick.partCachePrimPath, pick.partCacheSubset);
		}
		out << std::format("resolve: palette index {} -> materialData {}{}\n", pick.paletteIndexUsed, Index(pick.resolvedMaterialDataIndex),
			pick.hasRecord && pick.recordMaterialTableIndex != pick.resolvedMaterialDataIndex ? "  ** differs from the surface record **" : "");
		for (std::size_t slot = 0; slot < pick.palette.size(); ++slot) {
			const auto& entry = pick.palette[slot];
			out << std::format("  palette[{}]: materialData {} eval {} reyesEval {} bucket {}\n", slot, entry.materialDataIndex,
				entry.materialEvalCompileFlagsID, entry.materialReyesEvalCompileFlagsID, entry.rasterBucketIndex);
		}
		const auto describeMesh = [&](const char* label, const std::shared_ptr<Mesh>& mesh) {
			if (!mesh) {
				return;
			}
			if (mesh->material) {
				out << label << " material: " << DescribeMaterialForPick(*mesh->material) << "\n";
			}
			const auto& palette = mesh->GetMaterialPalette();
			for (std::size_t slot = 0; slot < palette.size(); ++slot) {
				if (palette[slot]) {
					out << std::format("  {} palette[{}]: ", label, slot) << DescribeMaterialForPick(*palette[slot]) << "\n";
				}
			}
		};
		describeMesh("draw mesh", pick.drawMesh);
		describeMesh("part mesh", pick.partMesh);
		if (!pick.error.empty()) {
			out << "stopped: " << pick.error << "\n";
		}
		return out.str();
	}
}
