#include "Assets/Import/AlphaCoverage.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <format>
#include <mutex>
#include <string_view>
#include <unordered_map>

#include <spdlog/spdlog.h>

#include "BasicRenderer/Assets/CpuTextureSampler.h"

namespace br::import
{
	namespace
	{
		// Changes when a mask or its use gives other voxels from the same texture.
		constexpr std::uint32_t kAlphaCoverageVersion = 1;
		constexpr std::size_t kKeptMaskBytes = 256ull << 20;

		std::uint64_t HashWords(std::uint64_t hash, const std::uint64_t* words, std::size_t count)
		{
			for (std::size_t i = 0; i < count; ++i) {
				hash = std::rotl(hash ^ words[i], 29) * 0x9e3779b97f4a7c15ull;
				hash ^= hash >> 32;
			}
			return hash;
		}

		std::shared_ptr<const AlphaCoverageMask> DecodeMask(const br::textures::TextureSource& texture, std::uint8_t reference)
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
			const auto sampler = SARP::Resources::CpuTextureSampler::Create(std::move(pixels));
			if (!sampler) {
				spdlog::warn("Voxels of cut-out '{}' keep its transparent texels: its format is not read on the CPU", texture.identity);
				return nullptr;
			}

			auto mask = std::make_shared<AlphaCoverageMask>();
			mask->width = static_cast<std::uint32_t>(dimensions.width);
			mask->height = static_cast<std::uint32_t>(dimensions.height);
			mask->drawn.assign((static_cast<std::size_t>(mask->width) * mask->height + 63u) / 64u, 0u);
			std::size_t bit = 0;
			for (std::uint32_t y = 0; y < mask->height; ++y) {
				const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(mask->height);
				for (std::uint32_t x = 0; x < mask->width; ++x, ++bit) {
					const float alpha = sampler->Sample((static_cast<float>(x) + 0.5f) / static_cast<float>(mask->width), v).a;
					if (alpha * 255.0f + 0.5f >= static_cast<float>(reference)) {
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

		std::uint32_t Texel(float coordinate, std::uint32_t size, bool wrap)
		{
			coordinate = wrap ? coordinate - std::floor(coordinate) : std::clamp(coordinate, 0.0f, 1.0f);
			return std::min(static_cast<std::uint32_t>(coordinate * static_cast<float>(size)), size - 1u);
		}
	}

	std::shared_ptr<const AlphaCoverageMask> LoadAlphaCoverageMask(const br::textures::TextureSource& texture, std::uint8_t reference)
	{
		static std::mutex mutex;
		static std::unordered_map<std::string, std::shared_ptr<const AlphaCoverageMask>> kept;
		static std::size_t keptBytes = 0;

		const std::string key = std::format("{}|{}|{}", texture.identity, texture.version, reference);
		{
			std::scoped_lock lock(mutex);
			if (const auto found = kept.find(key); found != kept.end()) return found->second;
		}
		// Not waited for by others that want the same one: an import's task must not wait for another task.
		auto mask = DecodeMask(texture, reference);
		std::scoped_lock lock(mutex);
		const std::size_t bytes = mask ? mask->drawn.size() * sizeof(std::uint64_t) : 0u;
		if (keptBytes + bytes > kKeptMaskBytes) {
			kept.clear();
			keptBytes = 0;
		}
		if (kept.emplace(key, mask).second) keptBytes += bytes;
		return mask;
	}

	bool AlphaCoverage::Drawn(float u, float v) const
	{
		u = u * uvScale[0] + uvOffset[0];
		v = v * uvScale[1] + uvOffset[1];
		if (!std::isfinite(u) || !std::isfinite(v)) return true;
		const std::size_t bit = static_cast<std::size_t>(Texel(v, mask->height, (textureClampMode & 1u) != 0u)) * mask->width +
			Texel(u, mask->width, (textureClampMode & 2u) != 0u);
		return ((mask->drawn[bit / 64u] >> (bit % 64u)) & 1ull) != 0u;
	}

	std::string AlphaCoverage::CacheIdentitySuffix() const
	{
		return std::format("#alpha_coverage={}:{:016x}:{}:{:08x}{:08x}{:08x}{:08x}", kAlphaCoverageVersion, mask->contentHash, textureClampMode,
			std::bit_cast<std::uint32_t>(uvScale[0]), std::bit_cast<std::uint32_t>(uvScale[1]), std::bit_cast<std::uint32_t>(uvOffset[0]),
			std::bit_cast<std::uint32_t>(uvOffset[1]));
	}

	org::clod::VoxelCoverageMaterialSampler AlphaCoverage::MakeSampler() const
	{
		return [coverage = *this](const org::clod::VoxelCoverageHit& hit) {
			org::clod::VoxelCoverageMaterialSample sample{};
			sample.accepted = coverage.Drawn(hit.uv.x, hit.uv.y);
			return sample;
		};
	}
}
