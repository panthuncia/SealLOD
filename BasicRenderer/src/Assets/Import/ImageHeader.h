#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string_view>

namespace br::import {

	// What an image file's header says about its pixels, read without decoding them (for UsdPreviewSurface's colour space rule and
	// two-channel normals). PNG, JPEG, TGA, BMP, DDS, KTX2, EXR and Radiance HDR; anything else is not known.
	struct ImageHeaderInfo {
		enum class Tag : uint8_t {
			None,   // the file states no colour space
			Srgb,   // PNG sRGB chunk or a gAMA of 1/2.2, a DDS *_SRGB format, a KTX2's sRGB transfer
			Linear, // PNG gAMA of 1, floating-point formats (EXR, HDR, DDS float), signed ones, a KTX2's linear transfer
		};
		uint32_t channels = 0;        // stored channels: 1 grey, 2 grey and alpha (or BC5's two), 3 RGB, 4 RGBA
		uint32_t bitsPerChannel = 0;  // 8 for 8-bit (and block-compressed 8-bit) formats, 16, 32 for float
		Tag tag = Tag::None;
		bool twoChannelUnorm = false; // red and green only, unsigned (BC5, R8G8): a sampler reads blue 0
	};

	// `extension` (".tga", any case) names a format that has no signature.
	std::optional<ImageHeaderInfo> ReadImageHeader(std::span<const std::uint8_t> bytes, std::string_view extension = {});
	std::optional<ImageHeaderInfo> ReadImageHeader(const std::filesystem::path& file);

	// UsdUVTexture's sourceColorSpace "auto" (UsdPreviewSurface specification): the file's own colour space when it states one,
	// else sRGB for 8-bit images of three or four channels, raw for everything else. nullopt when the header is not readable.
	std::optional<bool> AutoColorSpaceIsSrgb(const ImageHeaderInfo& header);

} // namespace br::import
