// A LoadOnly cut-out's generated mips keep the first mip's coverage at the alpha it is tested against, and requests that test it
// differently are different textures. CPU only.
// Returns 0 pass, 1 bug, 2 broken setup.
#include <cstdint>
#include <cstdio>
#include <exception>
#include <memory>
#include <random>
#include <vector>

#include <BasicRenderer/Assets/Texture.h>
#include <BasicRenderer/Assets/TexturePipeline.h>

namespace {
constexpr std::uint32_t kSize = 64;

// Texels scattered over three tenths of the image: filtering leaves few of them above one half in the second mip, none in the third.
std::shared_ptr<TextureSourceData> Blades() {
	auto data = std::make_shared<TextureSourceData>();
	data->desc.format = rhi::Format::R8G8B8A8_UNorm;
	data->desc.channels = 4;
	org::ImageDimensions size{};
	size.width = kSize;
	size.height = kSize;
	size.rowPitch = kSize * 4u;
	size.slicePitch = kSize * kSize * 4u;
	data->desc.imageDimensions.push_back(size);
	auto pixels = std::make_shared<std::vector<std::uint8_t>>(kSize * kSize * 4u, std::uint8_t(255));
	std::minstd_rand random(7u);
	for (std::uint32_t texel = 0; texel < kSize * kSize; ++texel) (*pixels)[texel * 4u + 3u] = random() / 256u % 10u < 3u ? 255 : 0;
	data->subresources.push_back(std::move(pixels));
	return data;
}

br::textures::TextureRequest Request(std::uint8_t reference) {
	br::textures::TextureRequest request;
	request.source.identity = "proc:blades";
	request.source.data = br::textures::DecodedTextureSource{ .data = Blades() };
	request.preparation = br::textures::TexturePreparation::LoadOnly;
	request.generateMipMaps = true;
	request.processing.alphaCoverageReference = reference;
	return request;
}

// The share of a mip's texels that pass the test.
double Coverage(const TextureSourceData& data, std::size_t mip, std::uint8_t reference) {
	const auto& size = data.desc.imageDimensions[mip];
	const auto& bytes = *data.subresources[mip];
	std::uint32_t passed = 0;
	for (std::uint32_t y = 0; y < size.height; ++y) {
		for (std::uint32_t x = 0; x < size.width; ++x) passed += bytes[y * size.rowPitch + x * 4u + 3u] >= reference ? 1u : 0u;
	}
	return static_cast<double>(passed) / (static_cast<double>(size.width) * size.height);
}
}

int main() try {
	const std::uint8_t reference = AlphaCoverageReference(true, 0.5f);
	int result = 0;
	if (br::textures::TextureCacheKey(Request(reference)) == br::textures::TextureCacheKey(Request(0))) {
		std::printf("BUG a cut-out's texture is shared with a material that does not test it\n");
		result = 1;
	}
	const auto data = br::textures::LoadPreparedTextureOnCpu(br::textures::RequestTexture(Request(reference)));
	if (!data || data->desc.imageDimensions.empty()) {
		std::printf("BROKEN: no pixels\n");
		return 2;
	}
	if (data->desc.imageDimensions.size() != 7u || !data->hasFullMipChain) {
		std::printf("BUG %zu of 7 mips are made before the upload\n", data->desc.imageDimensions.size());
		return 1;
	}
	// DirectXTex measures coverage between the texels, so a mip's own share is near the first mip's, not equal.
	const double full = Coverage(*data, 0, reference);
	for (std::size_t mip = 2; mip < 4u; ++mip) {
		const double coverage = Coverage(*data, mip, reference);
		if (coverage < full * 0.5 || coverage > full * 2.0) std::printf("BUG mip %zu covers %.3f of %.3f\n", mip, coverage, full), result = 1;
	}
	// Without the reference the source is uploaded as decoded, its mips left to the GPU.
	const auto plain = br::textures::LoadPreparedTextureOnCpu(br::textures::RequestTexture(Request(0)));
	if (!plain || plain->desc.imageDimensions.size() != 1u) std::printf("BUG a texture nobody tests gets CPU mips\n"), result = 1;
	if (result == 0) std::printf("ok\n");
	return result;
} catch (const std::exception& error) {
	std::printf("BROKEN: %s\n", error.what());
	return 2;
}
