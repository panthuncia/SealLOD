// A base colour image is sRGB-encoded whatever its channel count (glTF 2.0, 3.9.2: "the first three components (RGB) MUST be encoded with
// the sRGB transfer function"; a gray image has R = G = B). The same gray stored with one and with three channels must be the same texture.
// CPU only.

#include "rev_test_support.h"

#include <BasicRenderer/Assets/CpuTextureSampler.h>
#include <BasicRenderer/Assets/Texture.h>
#include <BasicRenderer/Assets/TexturePipeline.h>

#include <DirectXTex.h>

#include <memory>
#include <optional>

namespace {
constexpr std::uint8_t kGray = 128;
constexpr std::size_t kSize = 16;

// An uncompressed .tga of one value: type 3 is gray, type 2 is colour.
std::shared_ptr<const std::vector<std::uint8_t>> Tga(std::size_t channels)
{
	std::vector<std::uint8_t> bytes(18u, std::uint8_t(0));
	bytes[2] = channels == 1u ? 3 : 2;
	bytes[12] = bytes[14] = static_cast<std::uint8_t>(kSize);
	bytes[16] = static_cast<std::uint8_t>(channels * 8u);
	bytes[17] = 0x20; // the first row is the top one
	bytes.resize(18u + kSize * kSize * channels, kGray);
	return std::make_shared<const std::vector<std::uint8_t>>(std::move(bytes));
}

// The stored (still encoded) red of the texture the renderer samples, and whether its format decodes sRGB.
struct Stored { int red; bool srgb; };
std::optional<Stored> Prepared(std::size_t channels)
{
	const std::string name = "import-gray-" + std::to_string(channels);
	br::textures::TextureRequest request;
	request.source.identity = name;
	request.source.version = "1";
	request.source.formatHint = ".tga";
	request.source.data = br::textures::MemoryTextureSource{ .bytes = Tga(channels) };
	request.preferSRGB = true;
	request.processing = MakeMaterialTextureProcessingSettings(TextureSemantic::BaseColor, true, name);
	const auto data = br::textures::LoadPreparedTextureOnCpu(br::textures::RequestTexture(std::move(request)));
	if (!data || data->subresources.empty() || !data->subresources[0]) return std::nullopt;
	const auto& size = data->desc.imageDimensions[0];
	const DXGI_FORMAT format = SARP::Resources::CpuTextureToDxgi(data->desc.format); // unknown unless block-compressed, which the settings ask for
	if (!DirectX::IsCompressed(format)) return std::nullopt;
	const DirectX::Image image{ size.width, size.height, format, static_cast<std::size_t>(size.rowPitch), static_cast<std::size_t>(size.slicePitch),
		data->subresources[0]->data() };
	DirectX::ScratchImage plain; // the target has the source's encoding, so the values stay as stored
	if (FAILED(DirectX::Decompress(image, DirectX::IsSRGB(format) ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM, plain))) return std::nullopt;
	return Stored{ plain.GetPixels()[0], DirectX::IsSRGB(format) };
}

int Run(const std::filesystem::path&)
{
	const auto colour = Prepared(3);
	if (!rev::Control(colour && colour->srgb && std::abs(colour->red - kGray) <= 3, "a three-channel gray of 128 is stored as 128, sRGB")) return rev::kBroken;
	const auto gray = Prepared(1);
	if (!rev::Control(gray.has_value(), "the one-channel image is prepared")) return rev::kBroken;
	if (!gray->srgb || std::abs(gray->red - kGray) > 3) {
		std::printf("BUG import-F2: expected a one-channel gray of 128 to be stored as 128, sRGB, got %d, %s\n", gray->red, gray->srgb ? "sRGB" : "linear");
		return rev::kBug;
	}
	return rev::kPass;
}
}

int main()
{
	return rev::Main("import8_gray_base_color", Run);
}
