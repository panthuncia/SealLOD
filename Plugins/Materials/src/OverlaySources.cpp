#include "Materials/OverlaySources.h"

#include <algorithm>
#include <bit>
#include <format>

#include "Materials/ComposePlans.h"

namespace materials {

	uint32_t OverlaySourceId(std::string_view name) {
		uint32_t h = 0x811c9dc5u;
		for (const unsigned char c : name) h = (h ^ c) * 0x01000193u;
		return h;
	}

	std::vector<std::array<uint32_t, 4>> PackOverlayRecord(const OverlayBinding &binding) {
		const auto f = [](float v) { return std::bit_cast<uint32_t>(v); };
		std::vector<std::array<uint32_t, 4>> rows(kOverlayRecordRows);
		rows[0] = {OverlaySourceId(binding.source), static_cast<uint32_t>(binding.policy), binding.flags, f(binding.thickness)};
		rows[1] = {f(binding.weight), f(binding.offset), f(binding.band), 0u};
		for (size_t k = 0; k < 4; ++k) {
			rows[2][k] = f(binding.sourceA[k]);
			rows[3][k] = f(binding.sourceB[k]);
		}
		return rows;
	}

	float OverlayPolicyDistance(OverlayPolicy policy, float distance, std::array<float, 3> normal, std::array<float, 3> view) {
		if (policy != OverlayPolicy::ViewDepth) return distance;
		// The source locally the plane of its normal: the perpendicular depth d n.y, along the view ray over n . v (a ray that
		// never meets the plane, n . v <= 0, is as far as kOverlayViewCosineFloor allows: deep behind it).
		const float cosine = (std::max)(normal[0] * view[0] + normal[1] * view[1] + normal[2] * view[2], kOverlayViewCosineFloor);
		return distance * normal[1] / cosine;
	}

	float OverlayWeight(OverlayPolicy policy, float weight, float offset, float band, float distance) {
		const auto saturate = [](float x) { return std::clamp(x, 0.0f, 1.0f); };
		if (policy != OverlayPolicy::Height && policy != OverlayPolicy::ViewDepth) return saturate(weight);
		const float x = distance - offset;
		const float ramp = band > 0.0f ? saturate(x / band) : (x >= 0.0f ? 1.0f : 0.0f);
		return saturate(weight) * ramp;
	}

	slab::NormalForm OverlaySlabShape() {
		slab::NormalForm form;
		slab::NormalFormClosure c;
		c.parameters.diffuseAlbedo = slab::Splat(0.5);
		c.parameters.f0 = slab::Splat(0.04);
		c.parameters.f90 = slab::Splat(1.0);
		c.parameters.roughness = 0.5;
		c.weight = 1.0;
		form.closures.push_back(c);
		return form;
	}

	OverlaySourceDesc PlaneOverlaySource(std::string name, slab::OverlayOperator op) {
		OverlaySourceDesc d;
		d.name = std::move(name);
		d.op = op;
		d.shape = OverlaySlabShape();
		d.include = "MaterialsShaders/include/overlayPlane.hlsli";
		d.distanceFunction = "MaterialsOverlayPlaneDistance";
		d.surfaceFunction = "MaterialsOverlayPlaneSurface";
		return d;
	}

	bool OverlaySourceSet::Add(OverlaySourceDesc source, std::string *error) {
		const auto fail = [&](std::string why) {
			if (error) *error = std::move(why);
			return false;
		};
		if (source.name.empty() || source.include.empty() || source.distanceFunction.empty() || source.surfaceFunction.empty())
			return fail("an overlay source needs a name, an include, a distance function and a surface function");
		if (source.shape.closures.empty()) return fail(std::format("overlay source '{}' has an empty shape", source.name));
		if (!(source.nearLimit > 0.0f)) return fail(std::format("overlay source '{}' has no near limit", source.name));
		const uint32_t id = OverlaySourceId(source.name);
		if (id == kComposeSourceNone) return fail(std::format("overlay source '{}' has id 0 (no source)", source.name));
		for (const OverlaySourceDesc &s : m_sources) {
			if (s.name == source.name) return fail(std::format("overlay source '{}' is registered already", source.name));
			if (OverlaySourceId(s.name) == id) return fail(std::format("overlay sources '{}' and '{}' have the same id", s.name, source.name));
		}
		m_sources.push_back(std::move(source));
		return true;
	}

	const OverlaySourceDesc *OverlaySourceSet::Find(std::string_view name) const {
		for (const OverlaySourceDesc &s : m_sources) {
			if (s.name == name) return &s;
		}
		return nullptr;
	}

	std::string OverlaySourceSet::DispatchText() const {
		std::string includes, nearLimits, distances, surfaces;
		std::vector<std::string> included;
		for (const OverlaySourceDesc &s : m_sources) {
			if (std::find(included.begin(), included.end(), s.include) == included.end()) {
				included.push_back(s.include);
				includes += std::format("#include \"{}\"\n", s.include);
			}
			const uint32_t id = OverlaySourceId(s.name);
			nearLimits += std::format("    case 0x{:08x}u: // {}\n        return asfloat(0x{:08x}u);\n", id, s.name, std::bit_cast<uint32_t>(s.nearLimit));
			distances += std::format("    case 0x{:08x}u: // {}\n        op = {}u;\n        return {}(q, r, distance, normal);\n", id, s.name, static_cast<uint32_t>(s.op),
									 s.distanceFunction);
			surfaces += std::format("    case 0x{:08x}u: // {}\n        return {}(q, r, t);\n", id, s.name, s.surfaceFunction);
		}
		return includes +
			   "\n// The source's near limit (linear view depth, world units); 0: no such source.\n"
			   "float MaterialsOverlayNearLimit(uint sourceId)\n"
			   "{\n    switch (sourceId)\n    {\n" +
			   nearLimits + "    default:\n        return 0.0f;\n    }\n}\n"
			   "\n// The source's distance at the query, its surface normal there and its operator; false: no such source (or none here).\n"
			   "bool MaterialsOverlayDistance(uint sourceId, MaterialsOverlayQuery q, MaterialsOverlayRecord r, out float distance, out float3 normal,\n"
			   "                              out uint op)\n"
			   "{\n    distance = 0.0f;\n    normal = float3(0.0f, 1.0f, 0.0f);\n    op = 0u;\n    switch (sourceId)\n    {\n" +
			   distances + "    default:\n        return false;\n    }\n}\n"
			   "\n// The source's surface at the query; false: none here.\n"
			   "bool MaterialsOverlaySurface(uint sourceId, MaterialsOverlayQuery q, MaterialsOverlayRecord r, out MaterialsTree t)\n"
			   "{\n    t = MaterialsTreeEmpty();\n    switch (sourceId)\n    {\n" +
			   surfaces + "    default:\n        return false;\n    }\n}\n";
	}

} // namespace materials
