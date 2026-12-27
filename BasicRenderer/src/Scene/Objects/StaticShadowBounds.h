#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <utility>
#include <vector>

#include <DirectXMath.h>

// World spheres (xyz centre, w radius) around shadow casters that arrive or leave in bulk, merged to a bounded number.
namespace br::render {

	// A sphere that contains every given one.
	inline DirectX::XMFLOAT4 EnclosingSphere(std::span<const DirectX::XMFLOAT4> spheres) {
		if (spheres.empty()) return {};
		if (spheres.size() == 1) return spheres.front();
		double low[3] = { std::numeric_limits<double>::max(), std::numeric_limits<double>::max(), std::numeric_limits<double>::max() };
		double high[3] = { -low[0], -low[1], -low[2] };
		for (const auto& sphere : spheres) {
			const double center[3] = { sphere.x, sphere.y, sphere.z };
			for (int axis = 0; axis < 3; ++axis) {
				low[axis] = (std::min)(low[axis], center[axis] - sphere.w);
				high[axis] = (std::max)(high[axis], center[axis] + sphere.w);
			}
		}
		DirectX::XMFLOAT4 result{ static_cast<float>((low[0] + high[0]) * 0.5), static_cast<float>((low[1] + high[1]) * 0.5),
			static_cast<float>((low[2] + high[2]) * 0.5), 0.0f };
		double radius = 0.0;
		for (const auto& sphere : spheres) {
			const double x = double(sphere.x) - result.x, y = double(sphere.y) - result.y, z = double(sphere.z) - result.z;
			radius = (std::max)(radius, std::sqrt(x * x + y * y + z * z) + sphere.w);
		}
		result.w = std::nextafter(static_cast<float>(radius), std::numeric_limits<float>::infinity());
		return result;
	}

	// Leaves at most `limit` (at least 1) spheres, which together contain every one given. Spheres whose centres share a cube of a grid
	// become one; the cubes are the smallest tried that leave few enough. Spheres that are not finite bound nothing and are dropped.
	inline void MergeShadowBounds(std::vector<DirectX::XMFLOAT4>& spheres, std::size_t limit) {
		limit = (std::max<std::size_t>)(limit, 1u);
		std::erase_if(spheres, [](const DirectX::XMFLOAT4& sphere) {
			return !std::isfinite(sphere.x) || !std::isfinite(sphere.y) || !std::isfinite(sphere.z) || !std::isfinite(sphere.w) || sphere.w < 0.0f;
		});
		if (spheres.size() <= limit) return;

		double low[3] = { spheres[0].x, spheres[0].y, spheres[0].z };
		double high[3] = { low[0], low[1], low[2] };
		for (const auto& sphere : spheres) {
			const double center[3] = { sphere.x, sphere.y, sphere.z };
			for (int axis = 0; axis < 3; ++axis) {
				low[axis] = (std::min)(low[axis], center[axis]);
				high[axis] = (std::max)(high[axis], center[axis]);
			}
		}
		const double extent = (std::max)({ high[0] - low[0], high[1] - low[1], high[2] - low[2] });
		// As if they lay on a plane, as a world's placements nearly do. No axis has more than sqrt(limit) + 1 cubes, which the key has bits for.
		double cube = extent > 0.0 ? extent / std::sqrt(static_cast<double>(limit)) : 1.0;
		std::vector<std::pair<std::uint64_t, std::uint32_t>> cubes(spheres.size());
		for (;; cube *= 1.5) { // ends: in a cube past the extent all are one
			for (std::size_t i = 0; i < spheres.size(); ++i) {
				const double center[3] = { spheres[i].x, spheres[i].y, spheres[i].z };
				std::uint64_t key = 0;
				for (int axis = 0; axis < 3; ++axis) key = (key << 21u) | static_cast<std::uint64_t>((center[axis] - low[axis]) / cube);
				cubes[i] = { key, static_cast<std::uint32_t>(i) };
			}
			std::sort(cubes.begin(), cubes.end());
			std::size_t count = 1;
			for (std::size_t i = 1; i < cubes.size(); ++i) count += cubes[i].first != cubes[i - 1].first ? 1u : 0u;
			if (count <= limit) break;
		}
		std::vector<DirectX::XMFLOAT4> merged, members;
		merged.reserve(limit);
		for (std::size_t first = 0; first < cubes.size();) {
			members.clear();
			std::size_t end = first;
			for (; end < cubes.size() && cubes[end].first == cubes[first].first; ++end) members.push_back(spheres[cubes[end].second]);
			merged.push_back(EnclosingSphere(members));
			first = end;
		}
		spheres = std::move(merged);
	}

} // namespace br::render
