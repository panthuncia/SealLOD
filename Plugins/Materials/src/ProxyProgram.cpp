#include "Materials/ProxyProgram.h"

#include <array>
#include <cmath>

#include "SlabCore/MaterialHlsl.h"

namespace materials {

	namespace {
		enum ProxyField : int { BaseColor, Metalness, Roughness, DiffuseRoughness, DielectricF0, MetalF0Scale, Emission, ProxyFieldCount };
		constexpr const char *kFieldNames[ProxyFieldCount] = {"baseColor", "metalness", "roughness", "diffuseRoughness", "dielectricF0", "metalF0Scale", "emission"};

		// Distinct values the program is compiled with: each finds its slot in the instance.
		slab::mg::library::OpenPBRSurfaceArguments SentinelArguments() {
			slab::mg::library::OpenPBRSurfaceArguments a = ProxyProgram::Arguments({});
			a.baseColor = {0.1031, 0.1032, 0.1033};
			a.metalness = 0.1034;
			a.roughness = 0.1035;
			a.diffuseRoughness = 0.1036;
			a.dielectricF0 = {0.1037, 0.1038, 0.1039};
			a.metalF0Scale = 0.1041;
			a.emission = {0.1042, 0.1043, 0.1044};
			return a;
		}
	} // namespace

	slab::mg::library::OpenPBRSurfaceArguments ProxyProgram::Arguments(const slab::mg::library::OpenPBRSurfaceArguments &from) {
		slab::mg::library::OpenPBRSurfaceArguments a;
		a.name = "br.proxy";
		const double baseScale = from.baseColorTexture.Present() ? 0.2 : 1.0;
		for (int c = 0; c < 3; ++c) a.baseColor[c] = from.baseColor[c] * baseScale;
		a.vertexColor = true;
		a.metalness = from.metalness * (from.metalnessTexture.Present() ? 0.5 : 1.0);
		a.roughness = from.roughness * (from.roughnessTexture.Present() ? 0.5 : 1.0);
		a.diffuseRoughness = from.diffuseRoughness;
		a.dielectricF0 = from.dielectricF0;
		a.metalF0Scale = from.metalF0Scale;
		a.emission = from.emissionTexture.Present() ? std::array<double, 3>{0.0, 0.0, 0.0} : from.emission;
		a.alphaMode = slab::mg::AlphaMode::Opaque;
		a.twoSided = true;
		return a;
	}

	ProxyProgram::ProxyProgram(const slab::mg::ProviderRegistry &providers, const slab::mg::CompileOptions &options) {
		const auto compiled = slab::mg::CompileMaterial(slab::mg::library::BuildOpenPBRSurface(SentinelArguments()), providers, options);
		if (!compiled.Ok() || slab::mg::HasErrors(compiled.diagnostics)) {
			m_error = slab::mg::FormatDiagnostics(compiled.diagnostics);
			return;
		}
		m_source.material = "br.proxy";
		m_source.program = compiled.program;
		m_source.instance = compiled.instance;
		m_source.source = slab::mg::GenerateProgramHlsl(*compiled.program, providers);
		if (!m_source.source.ok) {
			m_error = "the proxy program does not generate";
			return;
		}
		// Each slot holding a sentinel holds that argument (a colour: its three components).
		const auto close = [](double a, double b) { return std::abs(a - b) < 1e-9; };
		const std::array<std::array<double, 3>, ProxyFieldCount> marks{{{0.1031, 0.1032, 0.1033},
																		 {0.1034, -1, -1},
																		 {0.1035, -1, -1},
																		 {0.1036, -1, -1},
																		 {0.1037, 0.1038, 0.1039},
																		 {0.1041, -1, -1},
																		 {0.1042, 0.1043, 0.1044}}};
		std::array<bool, ProxyFieldCount> found{};
		m_fields.assign(compiled.instance.values.size(), -1);
		for (size_t slot = 0; slot < compiled.instance.values.size(); ++slot) {
			const slab::mg::Value &v = compiled.instance.values[slot];
			for (int field = 0; field < ProxyFieldCount; ++field) {
				const auto &m = marks[field];
				const uint32_t components = m[1] < 0.0 ? 1u : 3u;
				if (v.Components() < components) continue;
				bool match = true;
				for (uint32_t c = 0; c < components; ++c) match = match && close(v.f[c], m[c]);
				if (!match) continue;
				m_fields[slot] = field;
				found[field] = true;
				break;
			}
		}
		for (int field = 0; field < ProxyFieldCount; ++field) {
			if (!found[field]) m_unslotted.push_back(kFieldNames[field]);
		}
		m_ok = true;
	}

	std::optional<slab::mg::Instance> ProxyProgram::MakeInstance(const slab::mg::library::OpenPBRSurfaceArguments &arguments) const {
		if (!m_ok) return std::nullopt;
		const auto a = Arguments(arguments);
		slab::mg::Instance instance = m_source.instance;
		instance.familyBlock.clear();
		instance.familyBindings.clear();
		for (size_t slot = 0; slot < m_fields.size(); ++slot) {
			slab::mg::Value &v = instance.values[slot];
			switch (m_fields[slot]) {
			case BaseColor:
				for (int c = 0; c < 3; ++c) v.f[c] = a.baseColor[c];
				break;
			case Metalness: v.f[0] = a.metalness; break;
			case Roughness: v.f[0] = a.roughness; break;
			case DiffuseRoughness: v.f[0] = a.diffuseRoughness; break;
			case DielectricF0:
				for (int c = 0; c < 3; ++c) v.f[c] = a.dielectricF0[c];
				break;
			case MetalF0Scale: v.f[0] = a.metalF0Scale; break;
			case Emission:
				for (int c = 0; c < 3; ++c) v.f[c] = a.emission[c];
				break;
			default: break;
			}
		}
		instance.block = slab::mg::EncodeConstantBlock(m_source.program->Constants(), instance.values);
		return instance;
	}

} // namespace materials
