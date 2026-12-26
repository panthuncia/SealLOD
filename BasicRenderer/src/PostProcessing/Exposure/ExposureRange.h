#pragma once

#include <cmath>

// The luminances auto exposure tells apart. The histogram pass bins log2(luminance) over this range and the average pass turns
// the mean bin back into a luminance, so both must be given the same one, as logarithms.
namespace br::exposure {
inline constexpr float kMinLuminance = 0.1f;
inline constexpr float kMaxLuminance = 10.0f;

inline float MinLogLuminance() { return std::log2(kMinLuminance); }
inline float LogLuminanceRange() { return std::log2(kMaxLuminance) - std::log2(kMinLuminance); }
}
