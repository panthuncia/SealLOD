#pragma once

#include <filesystem>
#include <string>
#include <string_view>

// The files a glTF names. Its URIs are percent-encoded UTF-8 (glTF 2.0, 2.8; RFC 3986), and a narrow std::filesystem::path is
// read in the system code page on Windows, so neither a URI nor a decoded name may be made into a path directly.
namespace GlTFUri {

inline std::filesystem::path PathFromUtf8(std::string_view text)
{
	return std::filesystem::path(std::u8string(text.begin(), text.end()));
}

inline std::string Utf8FromPath(const std::filesystem::path& path)
{
	const std::u8string text = path.generic_u8string();
	return { text.begin(), text.end() };
}

inline bool IsData(std::string_view uri)
{
	return uri.starts_with("data:");
}

// The path a relative file URI names, relative to the glTF. A '%' that starts no escape stands for itself.
inline std::filesystem::path ToRelativePath(std::string_view uri)
{
	const auto hex = [](char c) {
		if (c >= '0' && c <= '9') return c - '0';
		if (c >= 'a' && c <= 'f') return c - 'a' + 10;
		if (c >= 'A' && c <= 'F') return c - 'A' + 10;
		return -1;
	};
	std::string decoded;
	decoded.reserve(uri.size());
	for (std::size_t i = 0; i < uri.size(); ++i) {
		if (uri[i] == '%' && i + 2 < uri.size() && hex(uri[i + 1]) >= 0 && hex(uri[i + 2]) >= 0) {
			decoded.push_back(static_cast<char>(hex(uri[i + 1]) * 16 + hex(uri[i + 2])));
			i += 2;
		} else {
			decoded.push_back(uri[i]);
		}
	}
	return PathFromUtf8(decoded);
}

}
