#include "Assets/Import/ImageHeader.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace br::import {

	namespace {

		using Bytes = std::span<const std::uint8_t>;

		uint32_t Be32(Bytes b, size_t at) { return (uint32_t(b[at]) << 24) | (uint32_t(b[at + 1]) << 16) | (uint32_t(b[at + 2]) << 8) | b[at + 3]; }
		uint32_t Be16(Bytes b, size_t at) { return (uint32_t(b[at]) << 8) | b[at + 1]; }
		uint32_t Le32(Bytes b, size_t at) { return b[at] | (uint32_t(b[at + 1]) << 8) | (uint32_t(b[at + 2]) << 16) | (uint32_t(b[at + 3]) << 24); }
		uint32_t Le16(Bytes b, size_t at) { return b[at] | (uint32_t(b[at + 1]) << 8); }

		bool Starts(Bytes b, std::string_view magic) {
			return b.size() >= magic.size() && std::memcmp(b.data(), magic.data(), magic.size()) == 0;
		}

		std::optional<ImageHeaderInfo> Png(Bytes b) {
			if (b.size() < 33 || std::memcmp(b.data() + 12, "IHDR", 4) != 0) return std::nullopt;
			ImageHeaderInfo info;
			const uint32_t depth = b[24], type = b[25];
			info.bitsPerChannel = type == 3 ? 8u : depth;
			switch (type) {
			case 0: info.channels = 1; break;
			case 2: info.channels = 3; break;
			case 3: info.channels = 3; break;
			case 4: info.channels = 2; break;
			case 6: info.channels = 4; break;
			default: return std::nullopt;
			}
			// The ancillary chunks before the image data. The sRGB chunk wins over an ICC profile, which wins over gAMA (PNG
			// specification, 11.3.3.5); an ICC profile counts as sRGB when its name says so, as stating nothing otherwise.
			bool srgb = false, iccSrgb = false, icc = false;
			std::optional<uint32_t> gamma;
			for (size_t at = 8; at + 12 <= b.size();) {
				const uint32_t length = Be32(b, at);
				const std::string_view type4(reinterpret_cast<const char*>(b.data() + at + 4), 4);
				if (type4 == "IDAT" || type4 == "IEND") break;
				const size_t data = at + 8;
				if (type4 == "tRNS" && type == 3) info.channels = 4;
				if (type4 == "sRGB") srgb = true;
				if (type4 == "gAMA" && data + 4 <= b.size()) gamma = Be32(b, data);
				if (type4 == "iCCP") {
					icc = true;
					std::string name;
					for (size_t i = data; i < b.size() && i < data + 80 && b[i] != 0; ++i) name.push_back(char(std::tolower(b[i])));
					iccSrgb = name.find("srgb") != std::string::npos;
				}
				at = data + size_t(length) + 4;
			}
			if (srgb || (icc && iccSrgb)) info.tag = ImageHeaderInfo::Tag::Srgb;
			else if (!icc && gamma) {
				if (*gamma >= 45000 && *gamma <= 46000) info.tag = ImageHeaderInfo::Tag::Srgb; // 1 / 2.2
				else if (*gamma == 100000) info.tag = ImageHeaderInfo::Tag::Linear;
			}
			return info;
		}

		std::optional<ImageHeaderInfo> Jpeg(Bytes b) {
			for (size_t at = 2; at + 4 <= b.size();) {
				if (b[at] != 0xFF) return std::nullopt;
				const uint8_t marker = b[at + 1];
				if (marker == 0xFF) { ++at; continue; }
				if (marker == 0xD8 || (marker >= 0xD0 && marker <= 0xD7) || marker == 0x01) { at += 2; continue; }
				const uint32_t length = Be16(b, at + 2);
				const bool frame = marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC;
				if (frame) {
					if (at + 10 > b.size()) return std::nullopt;
					ImageHeaderInfo info;
					info.bitsPerChannel = b[at + 4];
					info.channels = b[at + 9];
					return info;
				}
				if (marker == 0xDA) return std::nullopt; // scan data before a frame header
				at += 2 + size_t(length);
			}
			return std::nullopt;
		}

		std::optional<ImageHeaderInfo> Dds(Bytes b) {
			if (b.size() < 128) return std::nullopt;
			ImageHeaderInfo info;
			info.bitsPerChannel = 8;
			const uint32_t flags = Le32(b, 80);
			const std::string_view fourcc(reinterpret_cast<const char*>(b.data() + 84), 4);
			if (fourcc == "DX10") {
				if (b.size() < 132) return std::nullopt;
				const uint32_t format = Le32(b, 128);
				switch (format) {
				case 29: case 72: case 75: case 78: case 91: case 99: info.channels = 4; info.tag = ImageHeaderInfo::Tag::Srgb; break;
				case 93: info.channels = 3; info.tag = ImageHeaderInfo::Tag::Srgb; break;
				case 28: case 71: case 74: case 77: case 87: case 98: info.channels = 4; break;
				case 88: info.channels = 3; break;
				case 61: case 80: case 81: info.channels = 1; break;
				case 49: case 83: info.channels = 2; info.twoChannelUnorm = true; break;
				case 84: info.channels = 2; break;
				case 11: info.channels = 4; info.bitsPerChannel = 16; break;                                  // R16G16B16A16_UNORM
				case 24: info.channels = 4; info.bitsPerChannel = 10; break;                                  // R10G10B10A2_UNORM
				case 35: info.channels = 2; info.bitsPerChannel = 16; info.twoChannelUnorm = true; break;     // R16G16_UNORM
				case 56: info.channels = 1; info.bitsPerChannel = 16; break;                                  // R16_UNORM
				case 51: info.channels = 2; break;                                                            // R8G8_SNORM
				case 31: info.channels = 4; info.tag = ImageHeaderInfo::Tag::Linear; break;                   // R8G8B8A8_SNORM
				case 6: info.channels = 3; info.bitsPerChannel = 32; info.tag = ImageHeaderInfo::Tag::Linear; break;           // R32G32B32_FLOAT
				case 26: case 67: info.channels = 3; info.bitsPerChannel = 16; info.tag = ImageHeaderInfo::Tag::Linear; break; // R11G11B10, R9G9B9E5
				case 95: case 96: info.channels = 3; info.bitsPerChannel = 16; info.tag = ImageHeaderInfo::Tag::Linear; break;
				case 10: info.channels = 4; info.bitsPerChannel = 16; info.tag = ImageHeaderInfo::Tag::Linear; break;
				case 2: info.channels = 4; info.bitsPerChannel = 32; info.tag = ImageHeaderInfo::Tag::Linear; break;
				case 16: case 34: info.channels = 2; info.bitsPerChannel = format == 16 ? 32u : 16u; info.tag = ImageHeaderInfo::Tag::Linear; break;
				case 41: case 54: info.channels = 1; info.bitsPerChannel = format == 41 ? 32u : 16u; info.tag = ImageHeaderInfo::Tag::Linear; break;
				default: return std::nullopt;
				}
				return info;
			}
			if (fourcc == "DXT1" || fourcc == "DXT2" || fourcc == "DXT3" || fourcc == "DXT4" || fourcc == "DXT5") info.channels = 4;
			else if (fourcc == "ATI1" || fourcc == "BC4U" || fourcc == "BC4S") info.channels = 1;
			else if (fourcc == "ATI2" || fourcc == "BC5U") {
				info.channels = 2;
				info.twoChannelUnorm = true;
			}
			else if (fourcc == "BC5S") info.channels = 2;
			else if (flags & 0x4) {
				// A D3DFMT code in the FourCC's place: A16B16G16R16, then R16F to A32B32G32R32F.
				const uint32_t code = Le32(b, 84);
				if (code == 36) {
					info.channels = 4;
					info.bitsPerChannel = 16;
				}
				else if (code >= 111 && code <= 116) {
					info.channels = 1u << ((code - 111) % 3);
					info.bitsPerChannel = code <= 113 ? 16u : 32u;
					info.tag = ImageHeaderInfo::Tag::Linear;
				}
				else return std::nullopt;
			}
			else {
				const uint32_t bits = Le32(b, 88);
				const bool alpha = (flags & 0x1) != 0;
				if (flags & 0x40) info.channels = bits == 32 && alpha ? 4u : 3u;
				else if (flags & 0x20000) info.channels = alpha ? 2u : 1u;
				else if (flags & 0x2) info.channels = 1; // alpha only
				else return std::nullopt;
			}
			return info;
		}

		// The transfer function of the basic data format descriptor, which every KTX2 file has, states the colour space.
		std::optional<ImageHeaderInfo> Ktx2(Bytes b) {
			if (b.size() < 80) return std::nullopt;
			const size_t transfer = size_t(Le32(b, 48)) + 14;
			if (transfer >= b.size()) return std::nullopt;
			ImageHeaderInfo info;
			info.bitsPerChannel = 8;
			switch (b[transfer]) {
			case 1: info.tag = ImageHeaderInfo::Tag::Linear; break; // KHR_DF_TRANSFER_LINEAR
			case 2: info.tag = ImageHeaderInfo::Tag::Srgb; break;   // KHR_DF_TRANSFER_SRGB
			default: return std::nullopt;
			}
			switch (Le32(b, 12)) { // vkFormat
			case 9: case 139: info.channels = 1; break;                                     // R8_UNORM, BC4_UNORM
			case 16: case 141: info.channels = 2; info.twoChannelUnorm = true; break;       // R8G8_UNORM, BC5_UNORM
			case 23: case 29: info.channels = 3; break;                                     // R8G8B8 UNORM and SRGB
			case 97: case 143: case 144: info.channels = 4; info.bitsPerChannel = 16; break; // R16G16B16A16_SFLOAT, BC6H
			case 109: info.channels = 4; info.bitsPerChannel = 32; break;                   // R32G32B32A32_SFLOAT
			default: info.channels = 4; break;
			}
			return info;
		}

		std::optional<ImageHeaderInfo> Tga(Bytes b) {
			if (b.size() < 18) return std::nullopt;
			const uint32_t type = b[2] & ~8u, depth = b[16], alphaBits = b[17] & 0x0F;
			ImageHeaderInfo info;
			info.bitsPerChannel = 8;
			if (type == 1) info.channels = 3;      // colour-mapped
			else if (type == 2) info.channels = depth == 32 || alphaBits ? 4u : 3u;
			else if (type == 3) info.channels = depth == 16 ? 2u : 1u;
			else return std::nullopt;
			return info;
		}

		std::optional<ImageHeaderInfo> Bmp(Bytes b) {
			if (b.size() < 30) return std::nullopt;
			const uint32_t bits = Le16(b, 28);
			ImageHeaderInfo info;
			info.bitsPerChannel = 8;
			info.channels = bits == 32 ? 4u : 3u;
			return info;
		}

		std::string Lower(std::string_view s) {
			std::string out(s);
			std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return char(std::tolower(c)); });
			return out;
		}

	} // namespace

	std::optional<ImageHeaderInfo> ReadImageHeader(Bytes bytes, std::string_view extension) {
		if (Starts(bytes, "\x89PNG\r\n\x1a\n")) return Png(bytes);
		if (Starts(bytes, "\xFF\xD8")) return Jpeg(bytes);
		if (Starts(bytes, "DDS ")) return Dds(bytes);
		if (Starts(bytes, "\xABKTX 20\xBB\r\n\x1a\n")) return Ktx2(bytes);
		if (Starts(bytes, "\x76\x2F\x31\x01")) {
			ImageHeaderInfo info; // OpenEXR: half or float, linear by definition; channels not read
			info.bitsPerChannel = 16;
			info.tag = ImageHeaderInfo::Tag::Linear;
			return info;
		}
		if (Starts(bytes, "#?RADIANCE") || Starts(bytes, "#?RGBE")) {
			ImageHeaderInfo info;
			info.channels = 3;
			info.bitsPerChannel = 32;
			info.tag = ImageHeaderInfo::Tag::Linear;
			return info;
		}
		if (Starts(bytes, "BM")) return Bmp(bytes);
		if (Lower(extension) == ".tga") return Tga(bytes);
		return std::nullopt;
	}

	std::optional<ImageHeaderInfo> ReadImageHeader(const std::filesystem::path& file) {
		std::ifstream in(file, std::ios::binary);
		if (!in) return std::nullopt;
		std::vector<std::uint8_t> bytes(256 * 1024);
		in.read(reinterpret_cast<char*>(bytes.data()), std::streamsize(bytes.size()));
		bytes.resize(size_t(in.gcount()));
		return ReadImageHeader(bytes, file.extension().string());
	}

	std::optional<bool> AutoColorSpaceIsSrgb(const ImageHeaderInfo& header) {
		if (header.tag == ImageHeaderInfo::Tag::Srgb) return true;
		if (header.tag == ImageHeaderInfo::Tag::Linear) return false;
		return header.bitsPerChannel == 8 && (header.channels == 3 || header.channels == 4);
	}

} // namespace br::import
