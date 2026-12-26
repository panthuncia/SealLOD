#pragma once

#include <algorithm>
#include <cstdint>
#include <stdexcept>

// A glTF names its data by counts and offsets, all of them taken from the file. They are checked against the bytes that are there
// before anything is allocated or read.
namespace GlTFAccessorRange {

// The bytes of a buffer view that its buffer really holds.
inline std::uint64_t ViewBytes(std::uint64_t viewOffset, std::uint64_t viewLength, std::uint64_t bufferLength)
{
	return viewOffset > bufferLength ? 0u : (std::min)(viewLength, bufferLength - viewOffset);
}

// Throws unless `count` elements of `elementBytes`, `stride` apart and starting at `offset`, lie within `length` bytes.
inline void RequireElements(std::uint64_t count, std::uint64_t elementBytes, std::uint64_t stride, std::uint64_t offset, std::uint64_t length)
{
	if (stride < elementBytes) throw std::runtime_error("glTF accessor stride is smaller than its elements");
	if (count == 0) return;
	if (offset > length || elementBytes > length - offset || count - 1 > (length - offset - elementBytes) / stride) {
		throw std::runtime_error("glTF accessor exceeds the data it names");
	}
}

} // namespace GlTFAccessorRange
