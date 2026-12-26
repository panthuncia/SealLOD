#include "BasicRenderer/Assets/MaterialCoverage.h"

#include "Integrations/Materials/Store/MaterialCoverageRow.h"

#include "BasicRenderer/Assets/Material.h"
#include "BasicRenderer/Assets/MaterialFlags.h"
#include "BasicRenderer/Assets/Texture.h"
#include "Integrations/Materials/MaterialDescriptionGraph.h"
#include "Integrations/Materials/Programs/BrMaterialPrograms.h"

#include <ORGClusterLOD/CLodOpacityMicromapCache.h>
#include <ORGMaterials/Graph/MaterialCompiler.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <string>

namespace br::render {

	uint32_t MaterialCoverageOmmIdentity(const MaterialCoverage& coverage) {
		if (!coverage.alphaTest) return 0u;
		// Programmable coverage (class 3): its row is a projection the any-hit replaces with the program (OP6.3c).
		if (coverage.program && coverage.coverageClass == static_cast<uint32_t>(org::materials::graph::CoverageClass::Programmable)) return 0u;
		org::clod::CLodCache::OpacityMicromapCoverageKey key{};
		if (coverage.reads.size() > key.reads.size()) return 0u;
		std::array<std::string, std::tuple_size_v<decltype(key.reads)>> textures; // the key only refers to them
		for (size_t i = 0; i < coverage.reads.size(); ++i) {
			const MaterialCoverageRead& read = coverage.reads[i];
			// The bake reads processed caches only, and finds them by this key.
			if (!read.texture || !read.texture->IsPipelineTexture()) return 0u;
			textures[i] = read.texture->PipelineCacheKey();
			// A clamped axis reads other texels past the texture's edge than a repeating one.
			const rhi::SamplerDesc& sampler = read.texture->SamplerState().GetDesc();
			if (sampler.addressU == rhi::AddressMode::Clamp) textures[i] += "|clamp-u";
			if (sampler.addressV == rhi::AddressMode::Clamp) textures[i] += "|clamp-v";
			key.reads[i].texture = textures[i];
			key.reads[i].channel = read.channel;
		}
		key.readCount = static_cast<uint32_t>(coverage.reads.size());
		key.uvSet = coverage.uvSet;
		key.transform = coverage.transform;
		key.cutoff = coverage.cutoff;
		key.factor = coverage.factor;
		return org::clod::CLodCache::OpacityMicromapIdentity(key);
	}

	MaterialCoverage DescriptionMaterialCoverage(const Material& material) {
		const MaterialData& data = material.GetData();
		MaterialCoverage coverage;
		coverage.alphaTest = (data.materialFlags & MaterialFlags::MATERIAL_ALPHA_TEST) != 0u;
		coverage.coverageClass = coverage.alphaTest ? 1u : 0u;
		coverage.factor = data.baseColorFactor.w;
		coverage.cutoff = data.alphaCutoff;
		// MaterialData's form: the linear part minus identity and the offset (BuildMaterialUvTransformGpu).
		coverage.transform = { 1.0f + data.uvTransformLinearDelta.x, data.uvTransformLinearDelta.y, data.uvTransformOffset.x,
			data.uvTransformLinearDelta.z, 1.0f + data.uvTransformLinearDelta.w, data.uvTransformOffset.y };
		const auto description = MaterialDescriptionRow(material.GetProgramSource(), material.GetGraphSource());
		coverage.uvSet = DescriptionCoverageUvSet(description, data.materialFlags);
		if ((data.materialFlags & MaterialFlags::MATERIAL_BASE_COLOR_TEXTURE) != 0u) coverage.reads.push_back({ material.GetBaseColorTexture(), 3u });
		if ((data.materialFlags & MaterialFlags::MATERIAL_OPACITY_TEXTURE) != 0u)
			coverage.reads.push_back({ material.GetOpacityTexture(), DescriptionCoverageOpacityChannel(description) });
		return coverage;
	}

	std::uint32_t DescriptionCoverageUvSet(const MaterialDescription* description, std::uint32_t materialFlags) {
		if (!description) return 0u;
		if ((materialFlags & MaterialFlags::MATERIAL_BASE_COLOR_TEXTURE) != 0u) return description->baseColor.uvSetIndex;
		if ((materialFlags & MaterialFlags::MATERIAL_OPACITY_TEXTURE) != 0u) return description->opacity.uvSetIndex;
		return 0u;
	}

	std::uint32_t DescriptionCoverageOpacityChannel(const MaterialDescription* description) {
		return description && !description->opacity.channels.empty() ? (std::min)(description->opacity.channels[0], 3u) : 0u;
	}

	std::optional<MaterialCoverage> ProgramMaterialCoverage(const org::materials::graph::Program& program, const org::materials::graph::CoverageRow& row,
		std::span<const std::shared_ptr<TextureAsset>> textures) {
		MaterialCoverage coverage;
		coverage.program = true;
		coverage.alphaTest = program.alphaMode == org::materials::graph::AlphaMode::Mask;
		coverage.coverageClass = static_cast<uint32_t>(program.coverage.cls);
		coverage.exact = row.exact;
		coverage.factor = static_cast<float>(row.factor);
		coverage.cutoff = static_cast<float>(row.cutoff);
		coverage.uvSet = row.uvSet;
		for (size_t i = 0; i < coverage.transform.size(); ++i) coverage.transform[i] = static_cast<float>(row.transform[i]);
		for (size_t i = 0; i < row.reads.size(); ++i) {
			// A read that resolves to no texture makes the material table keep the description's row.
			if (i >= textures.size() || !textures[i]) return std::nullopt;
			coverage.reads.push_back({ textures[i], row.reads[i].channel });
		}
		return coverage;
	}

	MaterialCoverage ContentMaterialCoverage(const Material& material) {
		// What MaterialManager::CompileContentProgram and ApplyContentCoverage do for a content row: convert, compile, derive the
		// coverage row and resolve its reads; any step that fails leaves the row the description's.
		const std::shared_ptr<const MaterialDescription> source = material.GetProgramSource();
		const std::shared_ptr<const MaterialGraphSource> graphSource = material.GetGraphSource();
		if (!source && !graphSource) return DescriptionMaterialCoverage(material);
		// A graph-sourced row has no description coverage (CS1b): without its program's row it tests nothing (no micromaps). A
		// Skyrim source's row is its description's (OP11.2b, W266), coverage included, so it is judged as a description's.
		const bool descriptionCoverage = MaterialDescriptionRow(source, graphSource) != nullptr;
		const auto fallback = [&] { return descriptionCoverage ? DescriptionMaterialCoverage(material) : MaterialCoverage{}; };
		const br::materials::MaterialDescriptionGraph converted = source ? br::materials::BuildMaterialDescriptionGraph(*source)
			: br::materials::BuildMaterialGraphSourceGraph(*graphSource);
		if (converted.gaps != 0u) return fallback();
		const auto providers = ContentProgramProviders();
		const org::materials::graph::CompileResult compiled = org::materials::graph::CompileMaterial(converted.graph, *providers, ContentProgramOptions());
		if (!compiled.Ok() || org::materials::graph::HasErrors(compiled.diagnostics)) return fallback();
		const org::materials::graph::CoverageRow row = org::materials::graph::DeriveCoverageRow(*compiled.program, compiled.instance, *providers);
		const auto textures = CoverageRowTextures(row, compiled.instance, converted.textures);
		auto coverage = ProgramMaterialCoverage(*compiled.program, row, textures);
		if (!coverage) return fallback();
		if (!descriptionCoverage) return *coverage;
		MaterialCoverage description = DescriptionMaterialCoverage(material);
		// The program's row computes the description's coverage: the material table then keeps the description's micromap identity
		// (MaterialManager::BuildCoverageRow), so the bake takes the description's exact values rather than the derived ones.
		if (SameMaterialCoverage(*coverage, description)) {
			description.program = true;
			description.coverageClass = coverage->coverageClass;
			description.exact = coverage->exact;
			return description;
		}
		return *coverage;
	}

	bool SameMaterialCoverage(const MaterialCoverage& a, const MaterialCoverage& b) {
		// As MaterialManager's SameCoverage compares two coverage rows: floats to 1e-5 relative, reads in either order.
		if (a.alphaTest != b.alphaTest) return false;
		if (!a.alphaTest) return true;
		const auto closeTo = [](float x, float y) { return std::abs(x - y) <= 1e-5f * (std::max)({ 1.0f, std::abs(x), std::abs(y) }); };
		if (!closeTo(a.factor, b.factor) || !closeTo(a.cutoff, b.cutoff) || a.uvSet != b.uvSet || a.reads.size() != b.reads.size()) return false;
		for (size_t i = 0; i < a.transform.size(); ++i)
			if (!closeTo(a.transform[i], b.transform[i])) return false;
		// One texture: the same asset, or the same processed texture (the description's converter may hold its own assets).
		const auto sameTexture = [](const std::shared_ptr<TextureAsset>& x, const std::shared_ptr<TextureAsset>& y) {
			return x == y || (x && y && x->IsPipelineTexture() && y->IsPipelineTexture() && x->PipelineCacheKey() == y->PipelineCacheKey());
		};
		const auto read = [&](const MaterialCoverageRead& x, const MaterialCoverageRead& y) { return sameTexture(x.texture, y.texture) && x.channel == y.channel; };
		if (a.reads.empty()) return true;
		if (a.reads.size() == 1u) return read(a.reads[0], b.reads[0]);
		return (read(a.reads[0], b.reads[0]) && read(a.reads[1], b.reads[1])) || (read(a.reads[0], b.reads[1]) && read(a.reads[1], b.reads[0]));
	}

	std::array<std::shared_ptr<TextureAsset>, org::materials::graph::kMaxCoverageReads> CoverageRowTextures(const org::materials::graph::CoverageRow& row,
		const org::materials::graph::Instance& instance, const std::map<std::string, std::shared_ptr<TextureAsset>>& files) {
		std::array<std::shared_ptr<TextureAsset>, org::materials::graph::kMaxCoverageReads> textures;
		for (size_t i = 0; i < row.reads.size() && i < textures.size(); ++i) {
			const uint32_t role = row.reads[i].role;
			if (role >= instance.bindings.size()) continue;
			const auto found = files.find(instance.bindings[role].file);
			if (found != files.end()) textures[i] = found->second;
		}
		return textures;
	}

} // namespace br::render
