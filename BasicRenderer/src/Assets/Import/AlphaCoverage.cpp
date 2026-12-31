#include "Assets/Import/AlphaCoverage.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <filesystem>
#include <format>
#include <functional>
#include <mutex>
#include <string_view>
#include <unordered_map>
#include <variant>

#include <ORGMaterials/Skyrim/SkyrimMaterial.h>
#include <spdlog/spdlog.h>

#include "BasicRenderer/Assets/CpuTextureSampler.h"

namespace br::import
{
	namespace
	{
		// Changes when a mask or its use gives other voxels from the same texture.
		constexpr std::uint32_t kAlphaCoverageVersion = 1;
		constexpr std::size_t kKeptMaskBytes = 256ull << 20;

		float EncodeSrgb(float linear)
		{
			return linear <= 0.0031308f ? linear * 12.92f : 1.055f * std::pow(linear, 1.0f / 2.4f) - 0.055f;
		}

		std::uint64_t HashWords(std::uint64_t hash, const std::uint64_t* words, std::size_t count)
		{
			for (std::size_t i = 0; i < count; ++i) {
				hash = std::rotl(hash ^ words[i], 29) * 0x9e3779b97f4a7c15ull;
				hash ^= hash >> 32;
			}
			return hash;
		}

		// value(x, y): the tested channel, 0 to 1.
		template <class Value>
		std::shared_ptr<const AlphaCoverageMask> MakeMask(std::uint32_t width, std::uint32_t height, std::uint8_t reference, bool drawnBelow, const Value& value)
		{
			auto mask = std::make_shared<AlphaCoverageMask>();
			mask->width = width;
			mask->height = height;
			mask->drawn.assign((static_cast<std::size_t>(mask->width) * mask->height + 63u) / 64u, 0u);
			std::size_t bit = 0;
			for (std::uint32_t y = 0; y < mask->height; ++y) {
				for (std::uint32_t x = 0; x < mask->width; ++x, ++bit) {
					const float tested = value(x, y) * 255.0f;
					if (drawnBelow ? tested - 0.5f <= static_cast<float>(reference) : tested + 0.5f >= static_cast<float>(reference)) {
						mask->drawn[bit / 64u] |= 1ull << (bit % 64u);
					}
					else {
						mask->allDrawn = false;
					}
				}
			}
			const std::uint64_t size = (static_cast<std::uint64_t>(mask->width) << 32) | mask->height;
			mask->contentHash = HashWords(HashWords(0xcbf29ce484222325ull, &size, 1), mask->drawn.data(), mask->drawn.size());
			return mask;
		}

		std::shared_ptr<const AlphaCoverageMask> DecodeMask(const br::textures::TextureSource& texture, std::uint8_t reference, std::uint8_t channel, bool drawnBelow)
		{
			br::textures::TextureRequest request;
			request.source = texture;
			request.preparation = br::textures::TexturePreparation::LoadOnly;
			std::shared_ptr<TextureSourceData> pixels;
			try {
				pixels = br::textures::DecodeTextureSource(request);
			}
			catch (const std::exception& e) {
				spdlog::warn("Voxels of cut-out '{}' keep its transparent texels: {}", texture.identity, e.what());
				return nullptr;
			}
			if (!pixels || pixels->desc.imageDimensions.empty()) return nullptr;
			const auto dimensions = pixels->desc.imageDimensions.front();
			// The sampler decodes the colour of an sRGB block format, which the reference is not.
			const bool encode = channel < 3u && rhi::helpers::IsBlockCompressed(pixels->desc.format) &&
				rhi::helpers::stripSrgb(pixels->desc.format) != pixels->desc.format;
			const auto sampler = SARP::Resources::CpuTextureSampler::Create(std::move(pixels));
			if (!sampler) {
				spdlog::warn("Voxels of cut-out '{}' keep its transparent texels: its format is not read on the CPU", texture.identity);
				return nullptr;
			}
			const auto width = static_cast<std::uint32_t>(dimensions.width), height = static_cast<std::uint32_t>(dimensions.height);
			return MakeMask(width, height, reference, drawnBelow, [&](std::uint32_t x, std::uint32_t y) {
				const auto texel = sampler->Sample((static_cast<float>(x) + 0.5f) / static_cast<float>(width), (static_cast<float>(y) + 0.5f) / static_cast<float>(height));
				const float value = channel == 0u ? texel.r : channel == 1u ? texel.g : channel == 2u ? texel.b : texel.a;
				return encode ? EncodeSrgb(value) : value;
			});
		}

		std::shared_ptr<const AlphaCoverageMask> KeptMask(const std::string& key, const std::function<std::shared_ptr<const AlphaCoverageMask>()>& make)
		{
			static std::mutex mutex;
			static std::unordered_map<std::string, std::shared_ptr<const AlphaCoverageMask>> kept;
			static std::size_t keptBytes = 0;
			{
				std::scoped_lock lock(mutex);
				if (const auto found = kept.find(key); found != kept.end()) return found->second;
			}
			// Not waited for by others that want the same one: an import's task must not wait for another task.
			auto mask = make();
			std::scoped_lock lock(mutex);
			const std::size_t bytes = mask ? mask->drawn.size() * sizeof(std::uint64_t) : 0u;
			if (keptBytes + bytes > kKeptMaskBytes) {
				kept.clear();
				keptBytes = 0;
			}
			if (kept.emplace(key, mask).second) keptBytes += bytes;
			return mask;
		}

		// The texel at a coordinate, or none in the border.
		std::optional<std::uint32_t> Texel(float coordinate, std::uint32_t size, bool wrap, bool mirror, bool border)
		{
			if (wrap && mirror) {
				coordinate -= 2.0f * std::floor(coordinate * 0.5f);
				if (coordinate > 1.0f) coordinate = 2.0f - coordinate;
			}
			else if (wrap) {
				coordinate -= std::floor(coordinate);
			}
			else {
				if (border && (coordinate < 0.0f || coordinate > 1.0f)) return std::nullopt;
				coordinate = std::clamp(coordinate, 0.0f, 1.0f);
			}
			return std::min(static_cast<std::uint32_t>(coordinate * static_cast<float>(size)), size - 1u);
		}
	}

	std::shared_ptr<const AlphaCoverageMask> LoadAlphaCoverageMask(const br::textures::TextureSource& texture, std::uint8_t reference, std::uint8_t channel, bool drawnBelow)
	{
		std::string version = texture.version;
		if (const auto* file = std::get_if<br::textures::FileTextureSource>(&texture.data); file && version.empty()) {
			std::error_code error;
			version = std::to_string(std::filesystem::last_write_time(file->path, error).time_since_epoch().count());
		}
		return KeptMask(std::format("{}|{}|{}|{}{}", texture.identity, version, reference, channel, drawnBelow ? "|below" : ""),
			[&] { return DecodeMask(texture, reference, channel, drawnBelow); });
	}

	std::shared_ptr<const AlphaCoverageMask> LoadAlphaCoverageMask(const std::string& image, std::uint8_t reference, const std::function<AlphaCoverageImage()>& decode)
	{
		return KeptMask(std::format("{}|{}", image, reference), [&]() -> std::shared_ptr<const AlphaCoverageMask> {
			const AlphaCoverageImage pixels = decode();
			if (pixels.width == 0u || pixels.height == 0u || pixels.rgba.size() < std::size_t{ 4 } * pixels.width * pixels.height) {
				spdlog::warn("Voxels of cut-out '{}' keep its transparent texels: it cannot be decoded", image);
				return nullptr;
			}
			return MakeMask(pixels.width, pixels.height, reference, false, [&](std::uint32_t x, std::uint32_t y) {
				return static_cast<float>(pixels.rgba[(std::size_t{ y } * pixels.width + x) * 4u + 3u]) / 255.0f;
			});
		});
	}

	bool MayMakeVoxels(const org::clod::ClusterLODBuilderSettings& settings, bool doubleSided)
	{
		const org::clod::ClusterLODBuilderSettings effective = org::clod::ApplyClusterLODBuilderEnvironmentOverrides(settings);
		if (effective.coveragePreservationMode == org::clod::ClusterLODCoveragePreservationMode::Voxel) return true;
		return effective.voxelFork == org::clod::ClusterLODVoxelForkMode::Forced ||
			(effective.voxelFork == org::clod::ClusterLODVoxelForkMode::Auto && (doubleSided || !effective.voxelForkDoubleSidedOnly));
	}

	AlphaCoverage CutOutTexture::Load() const
	{
		AlphaCoverage coverage = lookup;
		coverage.mask = LoadAlphaCoverageMask(*texture, reference, channel, drawnBelow);
		return coverage;
	}

	std::optional<CutOutTexture> DescriptionCutOut(const MaterialDescription& material, const OpenCutOutTexture& openTexture, std::string_view user)
	{
		CutOutTexture cutOut;
		cutOut.reference = AlphaCoverageReference(material.blendState == BlendState::BLEND_STATE_MASK, material.alphaCutoff,
			material.diffuseColor.w * material.opacity.factor.Get());
		if (cutOut.reference == 0u || material.baseColor.sourcePath.empty()) {
			return std::nullopt;
		}
		cutOut.texture = openTexture(material.baseColor.sourcePath);
		if (!cutOut.texture) {
			spdlog::warn("Voxels of '{}' keep the transparent texels of '{}': the texture is not found", user, material.baseColor.sourcePath);
			return std::nullopt;
		}
		AlphaCoverage& lookup = cutOut.lookup;
		lookup.textureClampMode = MaterialTextureClampMode(material);
		if (material.skyrimShader) {
			const auto& lighting = material.skyrimShader->lighting;
			lookup.uvScale = { static_cast<float>(lighting.uvScale[0]), static_cast<float>(lighting.uvScale[1]) };
			lookup.uvOffset = { static_cast<float>(lighting.uvOffset[0]), static_cast<float>(lighting.uvOffset[1]) };
		}
		else {
			DirectX::XMFLOAT4 linearDelta;
			DirectX::XMFLOAT2 offset;
			BuildMaterialUvTransformGpu(material.uvTransform, linearDelta, offset);
			lookup.uvScale = { 1.0f + linearDelta.x, 1.0f + linearDelta.w };
			lookup.uvSkew = { linearDelta.y, linearDelta.z };
			lookup.uvOffset = { offset.x, offset.y };
		}
		return cutOut;
	}

	org::clod::VoxelCoverageMaterial DescribeVoxelCutOut(const MaterialDescription& material, const OpenCutOutTexture& openTexture, std::string_view user)
	{
		const auto cutOut = DescriptionCutOut(material, openTexture, user);
		const auto coverage = cutOut ? cutOut->Load().Material() : nullptr;
		return coverage ? *coverage : org::clod::VoxelCoverageMaterial{};
	}

	bool AlphaCoverage::Drawn(float u, float v) const
	{
		const float s = u * uvScale[0] + v * uvSkew[0] + uvOffset[0];
		const float t = v * uvScale[1] + u * uvSkew[1] + uvOffset[1];
		if (!std::isfinite(s) || !std::isfinite(t)) return true;
		const auto column = Texel(s, mask->width, (textureClampMode & 2u) != 0u, (mirror & 2u) != 0u, (border & 2u) != 0u);
		const auto row = Texel(t, mask->height, (textureClampMode & 1u) != 0u, (mirror & 1u) != 0u, (border & 1u) != 0u);
		if (!column || !row) return borderDrawn;
		const std::size_t bit = static_cast<std::size_t>(*row) * mask->width + *column;
		return ((mask->drawn[bit / 64u] >> (bit % 64u)) & 1ull) != 0u;
	}

	std::string AlphaCoverage::CacheIdentitySuffix() const
	{
		std::string suffix = std::format("#alpha_coverage={}:{:016x}:{}:{:08x}{:08x}{:08x}{:08x}", kAlphaCoverageVersion, mask->contentHash, textureClampMode,
			std::bit_cast<std::uint32_t>(uvScale[0]), std::bit_cast<std::uint32_t>(uvScale[1]), std::bit_cast<std::uint32_t>(uvOffset[0]),
			std::bit_cast<std::uint32_t>(uvOffset[1]));
		// What a NIF's material never has is named only where there is some of it.
		if (mirror != 0u || border != 0u) suffix += std::format(":m{}b{}{}", mirror, border, borderDrawn ? "d" : "");
		if (uvSkew[0] != 0.0f || uvSkew[1] != 0.0f) {
			suffix += std::format(":s{:08x}{:08x}", std::bit_cast<std::uint32_t>(uvSkew[0]), std::bit_cast<std::uint32_t>(uvSkew[1]));
		}
		if (uvSet != 0u) suffix += std::format(":uv{}{}", uvSet, voxelsKeepUvSet ? "k" : "");
		return suffix;
	}

	std::shared_ptr<const org::clod::VoxelCoverageMaterial> AlphaCoverage::Material() const
	{
		if (!CutsOut()) return nullptr;
		auto material = std::make_shared<org::clod::VoxelCoverageMaterial>();
		material->uvSet = uvSet;
		material->voxelsKeepUvSet = voxelsKeepUvSet;
		material->identity = CacheIdentitySuffix();
		material->sampler = [coverage = *this](const org::clod::VoxelCoverageHit& hit) {
			org::clod::VoxelCoverageMaterialSample sample{};
			sample.accepted = coverage.Drawn(hit.uv.x, hit.uv.y);
			return sample;
		};
		return material;
	}
}
