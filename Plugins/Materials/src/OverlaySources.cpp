#include "Materials/OverlaySources.h"

#include <algorithm>
#include <bit>
#include <format>

namespace materials {

	uint32_t OverlaySourceId(std::string_view name) {
		uint32_t h = 0x811c9dc5u;
		for (const unsigned char c : name) h = (h ^ c) * 0x01000193u;
		return h;
	}

	std::vector<std::array<uint32_t, 4>> PackOverlayRecord(const OverlayBinding &binding) {
		const auto f = [](float v) { return std::bit_cast<uint32_t>(v); };
		std::vector<std::array<uint32_t, 4>> rows(kOverlayRecordRows);
		rows[0] = {OverlaySourceId(binding.source), static_cast<uint32_t>(binding.policy), 0u, f(binding.thickness)};
		rows[1] = {f(binding.weight), f(binding.offset), f(binding.band), f(binding.heightScale)};
		for (size_t k = 0; k < 4; ++k) {
			rows[2][k] = f(binding.sourceA[k]);
			rows[3][k] = f(binding.sourceB[k]);
		}
		return rows;
	}

	float OverlayWeight(OverlayPolicy policy, float weight, float offset, float band, float heightScale, float distance, float blendHeight) {
		const auto saturate = [](float x) { return std::clamp(x, 0.0f, 1.0f); };
		if (policy != OverlayPolicy::Height) return saturate(weight);
		const float x = distance - offset - heightScale * blendHeight;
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
		d.domain = OverlayDomain::Field;
		d.op = op;
		d.shape = OverlaySlabShape();
		d.include = "MaterialsShaders/include/overlayPlane.hlsli";
		d.function = "MaterialsOverlayPlane";
		return d;
	}

	bool OverlaySourceSet::Add(OverlaySourceDesc source, std::string *error) {
		const auto fail = [&](std::string why) {
			if (error) *error = std::move(why);
			return false;
		};
		if (source.name.empty() || source.include.empty() || source.function.empty()) return fail("an overlay source needs a name, an include and a function");
		if (source.shape.closures.empty()) return fail(std::format("overlay source '{}' has an empty shape", source.name));
		const uint32_t id = OverlaySourceId(source.name);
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

	std::vector<slab::mg::OverlayShape> OverlaySourceSet::Shapes() const {
		std::vector<slab::mg::OverlayShape> out;
		for (const OverlaySourceDesc &s : m_sources) out.push_back({s.name, s.op, s.shape});
		return out;
	}

	uint32_t OverlaySourceSet::MaxClosures() const {
		size_t most = 1u;
		for (const OverlaySourceDesc &s : m_sources) most = (std::max)(most, s.shape.closures.size());
		return static_cast<uint32_t>(most);
	}

	std::string OverlaySourceSet::DispatchText() const {
		std::string includes, cases;
		std::vector<std::string> included;
		for (const bool screen : {false, true}) {
			std::string blockIncludes, blockCases;
			for (const OverlaySourceDesc &s : m_sources) {
				if ((s.domain == OverlayDomain::Screen) != screen) continue;
				if (std::find(included.begin(), included.end(), s.include) == included.end()) {
					included.push_back(s.include);
					blockIncludes += std::format("#include \"{}\"\n", s.include);
				}
				blockCases += std::format("    case 0x{:08x}u: // {}\n        op = {}u;\n        return {}(q, r, o);\n", OverlaySourceId(s.name), s.name,
										  static_cast<uint32_t>(s.op), s.function);
			}
			if (blockCases.empty()) continue;
			if (screen) {
				includes += "#if defined(MATERIALS_OVERLAY_SCREEN)\n" + blockIncludes + "#endif\n";
				cases += "#if defined(MATERIALS_OVERLAY_SCREEN)\n" + blockCases + "#endif\n";
			} else {
				includes += blockIncludes;
				cases += blockCases;
			}
		}
		return includes +
			   "\n// The source's surface and distance at the query, and its operator; false: no such source (or none here).\n"
			   "bool MaterialsOverlayDispatch(uint sourceId, MaterialsOverlayQuery q, MaterialsOverlayRecord r, out MaterialsOverlaySample o, out uint op)\n"
			   "{\n    o = MaterialsOverlaySampleNone();\n    op = 0u;\n    switch (sourceId)\n    {\n" +
			   cases + "    default:\n        return false;\n    }\n}\n";
	}

} // namespace materials
