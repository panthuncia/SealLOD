#pragma once
// Run-time composition's overlay sources in BasicRenderer (docs/material/Materials_Overhaul_Plan.md §7, OP7.1, OP7.4 and OP7.5).

#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>

#include <Materials/OverlaySources.h>

namespace br::render {

	// Registers an overlay source (Materials/OverlaySources.h) for the process, at any time. No program's identity depends on
	// the sources: a row whose object opts into a source (Renderer::SetInstanceMaterialOverlay) draws through its program's
	// compose variant, whose bin, ray hit variant and path tracer kernel compose the overlay; every other row keeps its program
	// and pays nothing. False, with `error` set, for a source the set refuses (a name already registered, no function).
	bool RegisterMaterialOverlaySource(::materials::OverlaySourceDesc source, std::string* error = nullptr);
	// The registered sources: a snapshot, which a later registration does not change.
	std::shared_ptr<const ::materials::OverlaySourceSet> MaterialOverlaySources();

	// A screen overlay layer (OP7.5; Renderer::SetMaterialOverlayLayer; a decal): a box, the operator its pixels compose with and
	// the weight that scales its program's coverage. Every primary pixel inside the box receives it (no opt-in); the module's
	// compose pass applies the accumulated layers after material evaluation (MaterialEvaluation.h Stage::Compose). Primary
	// visibility only: reflections and the path tracer ignore it. The box is the unit box at the origin in layer space, projected along its z: its UV is
	// (x + 0.5, 0.5 - y), D3D texture space.
	struct MaterialOverlayLayer {
		std::array<float, 12> worldToLayer{}; // rows 0-2 of the world-to-layer transform (3x4, row-major)
		uint32_t op = 0;                      // 0 MixOver, 1 LayerOver
		float weight = 1.0f;
		float thickness = 0.0f;               // LayerOver: the top's thickness (meters)
	};

	// A decal's box: centred at `center`, `size` along its right, up and projection axes (width, height, depth), projecting along
	// `direction` (unit or not). Its up is world +Y, or -Z when the projection is near vertical.
	inline MaterialOverlayLayer MakeMaterialOverlayBox(std::array<float, 3> center, std::array<float, 3> size, std::array<float, 3> direction) {
		using V = std::array<float, 3>;
		const auto dot = [](const V& a, const V& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
		const auto cross = [](const V& a, const V& b) { return V{ a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] }; };
		const auto normalize = [&](V a) {
			const float l = std::sqrt(dot(a, a));
			return l > 0.0f ? V{ a[0] / l, a[1] / l, a[2] / l } : V{ 0.0f, 0.0f, 1.0f };
		};
		const V z = normalize(direction);
		const V hint = std::abs(z[1]) > 0.9f ? V{ 0.0f, 0.0f, -1.0f } : V{ 0.0f, 1.0f, 0.0f };
		const V x = normalize(cross(hint, z));
		const V y = cross(z, x);
		MaterialOverlayLayer layer;
		const V axes[3] = { x, y, z };
		for (int r = 0; r < 3; ++r) {
			const float s = size[r] != 0.0f ? 1.0f / size[r] : 0.0f;
			for (int c = 0; c < 3; ++c) layer.worldToLayer[r * 4 + c] = axes[r][c] * s;
			layer.worldToLayer[r * 4 + 3] = -dot(axes[r], center) * s;
		}
		return layer;
	}

} // namespace br::render
