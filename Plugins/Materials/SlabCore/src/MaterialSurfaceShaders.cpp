#include "SlabCore/MaterialSurfaceShaders.h"

#include <array>
#include <optional>
#include <stdexcept>
#include <vector>

#include "SlabCore/MaterialLibraryFunctions.h"

namespace slab::mg {

	SurfaceShader RecogniseSurfaceShader(std::string_view nodedef) {
		if (nodedef == "ND_open_pbr_surface_surfaceshader") {
			return SurfaceShader::OpenPbr;
		}
		if (nodedef == "ND_standard_surface_surfaceshader" || nodedef == "ND_standard_surface_surfaceshader_100") {
			return SurfaceShader::StandardSurface;
		}
		if (nodedef == "ND_gltf_pbr_surfaceshader") {
			return SurfaceShader::GltfPbr;
		}
		if (nodedef == "ND_UsdPreviewSurface_surfaceshader") {
			return SurfaceShader::UsdPreviewSurface;
		}
		return SurfaceShader::None;
	}

	bool IsSurfaceShaderNode(std::string_view category) {
		return category == "open_pbr_surface" || category == "standard_surface" || category == "gltf_pbr" || category == "UsdPreviewSurface";
	}

	namespace {

		// MaterialX 1.39's definitions (libraries/bxdf), the inputs the mapping reads.
		constexpr std::array kOpenPbrInputs{
			SurfaceShaderInputDef{ "base_weight", BaseType::Float, "1.0", "" },
			SurfaceShaderInputDef{ "base_color", BaseType::Color3, "0.8, 0.8, 0.8", "" },
			SurfaceShaderInputDef{ "base_metalness", BaseType::Float, "0.0", "" },
			SurfaceShaderInputDef{ "base_diffuse_roughness", BaseType::Float, "0.0", "" },
			SurfaceShaderInputDef{ "specular_weight", BaseType::Float, "1.0", "" },
			SurfaceShaderInputDef{ "specular_color", BaseType::Color3, "1, 1, 1", "" },
			SurfaceShaderInputDef{ "specular_roughness", BaseType::Float, "0.3", "" },
			SurfaceShaderInputDef{ "specular_ior", BaseType::Float, "1.5", "" },
			SurfaceShaderInputDef{ "emission_luminance", BaseType::Float, "0.0", "" },
			SurfaceShaderInputDef{ "emission_color", BaseType::Color3, "1, 1, 1", "" },
			SurfaceShaderInputDef{ "geometry_normal", BaseType::Vector3, "", "Nworld" },
			SurfaceShaderInputDef{ "coat_weight", BaseType::Float, "0.0", "" },
			SurfaceShaderInputDef{ "coat_color", BaseType::Color3, "1, 1, 1", "" },
			SurfaceShaderInputDef{ "coat_roughness", BaseType::Float, "0.0", "" },
			SurfaceShaderInputDef{ "coat_ior", BaseType::Float, "1.6", "" },
			SurfaceShaderInputDef{ "coat_darkening", BaseType::Float, "1.0", "" },
			SurfaceShaderInputDef{ "geometry_coat_normal", BaseType::Vector3, "", "Nworld" },
			SurfaceShaderInputDef{ "fuzz_weight", BaseType::Float, "0.0", "" },
			SurfaceShaderInputDef{ "fuzz_color", BaseType::Color3, "1, 1, 1", "" },
			SurfaceShaderInputDef{ "fuzz_roughness", BaseType::Float, "0.5", "" },
			SurfaceShaderInputDef{ "geometry_opacity", BaseType::Float, "1", "" },
		};
		// ND_standard_surface_surfaceshader (version 1.0.1); the 1.0.0 definition (_100) differs in base and base_color only.
#define BR_STANDARD_SURFACE_INPUTS(BASE, BASE_COLOR)                                                                                         \
	SurfaceShaderInputDef{ "base", BaseType::Float, BASE, "" }, SurfaceShaderInputDef{ "base_color", BaseType::Color3, BASE_COLOR, "" },     \
		SurfaceShaderInputDef{ "diffuse_roughness", BaseType::Float, "0", "" }, SurfaceShaderInputDef{ "metalness", BaseType::Float, "0", "" }, \
		SurfaceShaderInputDef{ "specular", BaseType::Float, "1", "" }, SurfaceShaderInputDef{ "specular_color", BaseType::Color3, "1, 1, 1", "" }, \
		SurfaceShaderInputDef{ "specular_roughness", BaseType::Float, "0.2", "" },                                                         \
		SurfaceShaderInputDef{ "specular_IOR", BaseType::Float, "1.5", "" }, SurfaceShaderInputDef{ "emission", BaseType::Float, "0", "" },    \
		SurfaceShaderInputDef{ "emission_color", BaseType::Color3, "1, 1, 1", "" }, SurfaceShaderInputDef{ "normal", BaseType::Vector3, "", "Nworld" }, \
		SurfaceShaderInputDef{ "coat", BaseType::Float, "0", "" }, SurfaceShaderInputDef{ "coat_color", BaseType::Color3, "1, 1, 1", "" },      \
		SurfaceShaderInputDef{ "coat_roughness", BaseType::Float, "0.1", "" }, SurfaceShaderInputDef{ "coat_IOR", BaseType::Float, "1.5", "" }, \
		SurfaceShaderInputDef{ "coat_normal", BaseType::Vector3, "", "Nworld" }, SurfaceShaderInputDef{ "sheen", BaseType::Float, "0", "" },  \
		SurfaceShaderInputDef{ "sheen_color", BaseType::Color3, "1, 1, 1", "" },                                                           \
		SurfaceShaderInputDef{ "sheen_roughness", BaseType::Float, "0.3", "" }, SurfaceShaderInputDef{ "opacity", BaseType::Color3, "1, 1, 1", "" }
		constexpr std::array kStandardSurfaceInputs{ BR_STANDARD_SURFACE_INPUTS("1", "0.8, 0.8, 0.8") };
		constexpr std::array kStandardSurface100Inputs{ BR_STANDARD_SURFACE_INPUTS("0.8", "1, 1, 1") };
#undef BR_STANDARD_SURFACE_INPUTS
		constexpr std::array kGltfPbrInputs{
			SurfaceShaderInputDef{ "base_color", BaseType::Color3, "1, 1, 1", "" },
			SurfaceShaderInputDef{ "metallic", BaseType::Float, "1", "" },
			SurfaceShaderInputDef{ "roughness", BaseType::Float, "1", "" },
			SurfaceShaderInputDef{ "normal", BaseType::Vector3, "", "Nworld" },
			SurfaceShaderInputDef{ "specular", BaseType::Float, "1", "" },
			SurfaceShaderInputDef{ "specular_color", BaseType::Color3, "1, 1, 1", "" },
			SurfaceShaderInputDef{ "ior", BaseType::Float, "1.5", "" },
			SurfaceShaderInputDef{ "emissive", BaseType::Color3, "0, 0, 0", "" },
			SurfaceShaderInputDef{ "emissive_strength", BaseType::Float, "1", "" },
			SurfaceShaderInputDef{ "clearcoat", BaseType::Float, "0", "" },
			SurfaceShaderInputDef{ "clearcoat_roughness", BaseType::Float, "0", "" },
			SurfaceShaderInputDef{ "clearcoat_normal", BaseType::Vector3, "", "Nworld" },
			SurfaceShaderInputDef{ "sheen_color", BaseType::Color3, "0, 0, 0", "" },
			SurfaceShaderInputDef{ "sheen_roughness", BaseType::Float, "0", "" },
			SurfaceShaderInputDef{ "occlusion", BaseType::Float, "1", "" },
			SurfaceShaderInputDef{ "alpha_mode", BaseType::Integer, "0", "" },
			SurfaceShaderInputDef{ "alpha", BaseType::Float, "1", "" },
			SurfaceShaderInputDef{ "alpha_cutoff", BaseType::Float, "0.5", "" },
		};
		constexpr std::array kUsdPreviewSurfaceInputs{
			SurfaceShaderInputDef{ "diffuseColor", BaseType::Color3, "0.18, 0.18, 0.18", "" },
			SurfaceShaderInputDef{ "useSpecularWorkflow", BaseType::Integer, "0", "" },
			SurfaceShaderInputDef{ "metallic", BaseType::Float, "0", "" },
			SurfaceShaderInputDef{ "specularColor", BaseType::Color3, "0, 0, 0", "" },
			SurfaceShaderInputDef{ "ior", BaseType::Float, "1.5", "" },
			SurfaceShaderInputDef{ "roughness", BaseType::Float, "0.5", "" },
			SurfaceShaderInputDef{ "emissiveColor", BaseType::Color3, "0, 0, 0", "" },
			SurfaceShaderInputDef{ "normal", BaseType::Vector3, "0, 0, 1", "" },
			SurfaceShaderInputDef{ "clearcoat", BaseType::Float, "0", "" },
			SurfaceShaderInputDef{ "clearcoatRoughness", BaseType::Float, "0.01", "" },
			SurfaceShaderInputDef{ "opacity", BaseType::Float, "1", "" },
			SurfaceShaderInputDef{ "opacityThreshold", BaseType::Float, "0", "" },
			SurfaceShaderInputDef{ "occlusion", BaseType::Float, "1", "" },
			SurfaceShaderInputDef{ "displacement", BaseType::Float, "0", "" },
		};

		// The standard surface shaders through brlib's surface functions (moved here from the MaterialX loader's stand-in, OP9.6).
		struct Mapping {
			MaterialGraphBuilder& b;
			const std::string& node;
			SurfaceShaderInputs& inputs;
			std::set<std::string>* read;

			SurfaceShaderInput Get(const std::string& name, BaseType type) {
				if (read) {
					read->insert(name);
				}
				return inputs.Get(name, type);
			}
			Port P(const std::string& name, BaseType type) { return inputs.Materialize(Get(name, type), type, node + "/" + name); }
			// Whether an input selects structure: connected, or a literal other than `neutral`.
			bool Present(const std::string& name, BaseType type, double neutral) {
				const SurfaceShaderInput in = Get(name, type);
				if (in.kind == SurfaceShaderInput::Kind::Connected) {
					return true;
				}
				if (in.kind == SurfaceShaderInput::Kind::Unset) {
					return false;
				}
				for (uint32_t c = 0; c < in.value.Components(); ++c) {
					if (in.value.f[c] != neutral) {
						return true;
					}
				}
				return false;
			}
			bool Connected(const std::string& name, BaseType type) { return Get(name, type).kind == SurfaceShaderInput::Kind::Connected; }

			Port Op2(const char* op, BaseType type, Port x, Port y) { return { b.Node(op, type, { Arg("in1", x), Arg("in2", y) }), 0 }; }
			Port Mul(BaseType type, Port x, Port y) { return Op2("multiply", type, x, y); }

			// The shader's inputs (with their types) as the function's arguments of the same names; an input marked ifConnected
			// is passed only when connected (a normal: unconnected, the function's own geometric normal).
			struct In {
				const char* name;
				BaseType type;
				bool ifConnected = false;
			};
			std::vector<Arg> Args(std::initializer_list<In> list) {
				std::vector<Arg> args;
				for (const In& in : list) {
					if (in.ifConnected && !Connected(in.name, in.type)) {
						continue;
					}
					args.emplace_back(in.name, P(in.name, in.type));
				}
				return args;
			}
			// A call of the brlib surface function `definition`; a layer function gets the surface beneath as `base`.
			Port Call(const char* definition, std::vector<Arg> args, const char* suffix, std::optional<Port> base = std::nullopt) {
				if (base) {
					args.emplace_back("base", *base);
				}
				const uint32_t fn = library::LibraryFunction(b, definition);
				return { b.Call(fn, args, node + "/" + suffix), 0 };
			}

			void OpenPbr() {
				Port surface = Call("ND_br_open_pbr_base",
					Args({ { "base_weight", BaseType::Float }, { "base_color", BaseType::Color3 }, { "base_metalness", BaseType::Float },
						{ "base_diffuse_roughness", BaseType::Float }, { "specular_weight", BaseType::Float }, { "specular_color", BaseType::Color3 },
						{ "specular_roughness", BaseType::Float }, { "specular_ior", BaseType::Float }, { "emission_luminance", BaseType::Float },
						{ "emission_color", BaseType::Color3 }, { "geometry_normal", BaseType::Vector3, true } }),
					"base");
				const bool coat = Present("coat_weight", BaseType::Float, 0.0);
				if (coat) {
					surface = Call("ND_br_open_pbr_coat",
						Args({ { "coat_weight", BaseType::Float }, { "coat_color", BaseType::Color3 }, { "coat_roughness", BaseType::Float },
							{ "coat_ior", BaseType::Float }, { "coat_darkening", BaseType::Float }, { "geometry_coat_normal", BaseType::Vector3, true } }),
						"coat", surface);
				}
				if (Present("fuzz_weight", BaseType::Float, 0.0)) {
					// The fuzz follows the base's normal when there is no coat, else the geometric one (br_openpbr_surface's rule).
					surface = Call("ND_br_open_pbr_fuzz",
						Args({ { "fuzz_weight", BaseType::Float }, { "fuzz_color", BaseType::Color3 }, { "fuzz_roughness", BaseType::Float },
							{ "geometry_normal", BaseType::Vector3, !coat } }),
						"fuzz", surface);
				}
				b.Outputs().surface = surface;
				if (Present("geometry_opacity", BaseType::Float, 1.0)) {
					b.Outputs().coverage = P("geometry_opacity", BaseType::Float);
					b.Outputs().alphaMode = AlphaMode::Blend;
				}
			}

			void StandardSurface() {
				Port surface = Call("ND_br_standard_surface_base",
					Args({ { "base", BaseType::Float }, { "base_color", BaseType::Color3 }, { "diffuse_roughness", BaseType::Float },
						{ "metalness", BaseType::Float }, { "specular", BaseType::Float }, { "specular_color", BaseType::Color3 },
						{ "specular_roughness", BaseType::Float }, { "specular_IOR", BaseType::Float }, { "emission", BaseType::Float },
						{ "emission_color", BaseType::Color3 }, { "normal", BaseType::Vector3, true } }),
					"base");
				const bool coat = Present("coat", BaseType::Float, 0.0);
				if (coat) {
					surface = Call("ND_br_standard_surface_coat",
						Args({ { "coat", BaseType::Float }, { "coat_color", BaseType::Color3 }, { "coat_roughness", BaseType::Float },
							{ "coat_IOR", BaseType::Float }, { "coat_normal", BaseType::Vector3, true } }),
						"coat", surface);
				}
				if (Present("sheen", BaseType::Float, 0.0)) {
					surface = Call("ND_br_standard_surface_sheen",
						Args({ { "sheen", BaseType::Float }, { "sheen_color", BaseType::Color3 }, { "sheen_roughness", BaseType::Float },
							{ "normal", BaseType::Vector3, !coat } }),
						"sheen", surface);
				}
				b.Outputs().surface = surface;
				if (Present("opacity", BaseType::Color3, 1.0)) {
					b.Outputs().coverage = { b.Node("extract", BaseType::Float, { Arg("in", P("opacity", BaseType::Color3)), Arg("index", Value::Integer(0)) }), 0 };
					b.Outputs().alphaMode = AlphaMode::Blend;
				}
			}

			void GltfPbr() {
				Port surface = Call("ND_br_gltf_pbr_base",
					Args({ { "base_color", BaseType::Color3 }, { "metallic", BaseType::Float }, { "roughness", BaseType::Float },
						{ "normal", BaseType::Vector3, true }, { "specular", BaseType::Float }, { "specular_color", BaseType::Color3 },
						{ "ior", BaseType::Float }, { "emissive", BaseType::Color3 }, { "emissive_strength", BaseType::Float } }),
					"base");
				const bool coat = Present("clearcoat", BaseType::Float, 0.0);
				if (coat) {
					surface = Call("ND_br_gltf_clearcoat",
						Args({ { "clearcoat", BaseType::Float }, { "clearcoat_roughness", BaseType::Float }, { "clearcoat_normal", BaseType::Vector3, true } }),
						"clearcoat", surface);
				}
				if (Present("sheen_color", BaseType::Color3, 0.0)) {
					std::vector<Arg> args = Args({ { "sheen_color", BaseType::Color3 }, { "sheen_roughness", BaseType::Float } });
					if (!coat && Connected("normal", BaseType::Vector3)) {
						args.emplace_back("normal", P("normal", BaseType::Vector3));
					}
					surface = Call("ND_br_gltf_sheen", std::move(args), "sheen", surface);
				}
				MaterialOutputs& o = b.Outputs();
				o.surface = surface;
				if (Present("occlusion", BaseType::Float, 1.0)) {
					o.occlusion = P("occlusion", BaseType::Float);
				}
				const SurfaceShaderInput mode = Get("alpha_mode", BaseType::Integer);
				const int32_t alphaMode = mode.kind == SurfaceShaderInput::Kind::Literal ? mode.value.i : 0;
				if (alphaMode == 1 || alphaMode == 2) {
					o.alphaMode = alphaMode == 1 ? AlphaMode::Mask : AlphaMode::Blend;
					o.coverage = P("alpha", BaseType::Float);
					o.alphaCutoff = P("alpha_cutoff", BaseType::Float);
				}
			}

			// brlib's br_usd_preview_surface_base (metallic workflow) or _specular_base, then _clearcoat (W122, OP9.6).
			void UsdPreviewSurface() {
				const SurfaceShaderInput workflow = Get("useSpecularWorkflow", BaseType::Integer);
				const bool specularWorkflow = workflow.kind == SurfaceShaderInput::Kind::Literal && workflow.value.i != 0;
				std::vector<Arg> args;
				args.emplace_back("diffuseColor", P("diffuseColor", BaseType::Color3));
				if (specularWorkflow) {
					args.emplace_back("specularColor", P("specularColor", BaseType::Color3));
				} else {
					args.emplace_back("metallic", P("metallic", BaseType::Float));
					args.emplace_back("ior", P("ior", BaseType::Float));
				}
				args.emplace_back("roughness", P("roughness", BaseType::Float));
				args.emplace_back("emissiveColor", P("emissiveColor", BaseType::Color3));
				if (Connected("normal", BaseType::Vector3)) {
					// UsdPreviewSurface's normal is a tangent-space direction; normalmap decodes 2 in - 1.
					const Port encoded = Op2("add", BaseType::Vector3, Mul(BaseType::Vector3, P("normal", BaseType::Vector3), b.Float(0.5)), b.Float(0.5));
					args.emplace_back("normal", Port{ b.Node("normalmap", BaseType::Vector3, { Arg("in", encoded) }), 0 });
				}
				Port surface = Call(specularWorkflow ? "ND_br_usd_preview_surface_specular_base" : "ND_br_usd_preview_surface_base", std::move(args), "base");
				if (Present("clearcoat", BaseType::Float, 0.0)) {
					surface = Call("ND_br_usd_preview_surface_clearcoat",
						Args({ { "clearcoat", BaseType::Float }, { "clearcoatRoughness", BaseType::Float } }), "clearcoat", surface);
				}
				MaterialOutputs& o = b.Outputs();
				o.surface = surface;
				if (Present("opacityThreshold", BaseType::Float, 0.0)) {
					o.alphaMode = AlphaMode::Mask;
					o.coverage = P("opacity", BaseType::Float);
					o.alphaCutoff = P("opacityThreshold", BaseType::Float);
				} else if (Present("opacity", BaseType::Float, 1.0)) {
					o.alphaMode = AlphaMode::Blend;
					o.coverage = P("opacity", BaseType::Float);
				}
				if (Present("occlusion", BaseType::Float, 1.0)) {
					o.occlusion = P("occlusion", BaseType::Float);
				}
				if (Present("displacement", BaseType::Float, 0.0)) {
					o.displacement = P("displacement", BaseType::Float);
				}
			}
		};

	} // namespace

	void BuildSurfaceShader(MaterialGraphBuilder& b, SurfaceShader kind, const std::string& node, SurfaceShaderInputs& inputs, std::set<std::string>* read) {
		Mapping m{ b, node, inputs, read };
		switch (kind) {
		case SurfaceShader::OpenPbr: m.OpenPbr(); break;
		case SurfaceShader::StandardSurface: m.StandardSurface(); break;
		case SurfaceShader::GltfPbr: m.GltfPbr(); break;
		case SurfaceShader::UsdPreviewSurface: m.UsdPreviewSurface(); break;
		case SurfaceShader::None: throw std::invalid_argument("BuildSurfaceShader: no shader for " + node);
		}
	}

	std::span<const SurfaceShaderInputDef> SurfaceShaderInputDefs(SurfaceShader kind, std::string_view nodedef) {
		switch (kind) {
		case SurfaceShader::OpenPbr: return kOpenPbrInputs;
		case SurfaceShader::StandardSurface:
			if (nodedef == "ND_standard_surface_surfaceshader_100") return kStandardSurface100Inputs;
			return kStandardSurfaceInputs;
		case SurfaceShader::GltfPbr: return kGltfPbrInputs;
		case SurfaceShader::UsdPreviewSurface: return kUsdPreviewSurfaceInputs;
		default: return {};
		}
	}

	const SurfaceShaderInputDef* FindSurfaceShaderInput(SurfaceShader kind, std::string_view name, std::string_view nodedef) {
		for (const SurfaceShaderInputDef& def : SurfaceShaderInputDefs(kind, nodedef)) {
			if (def.name == name) {
				return &def;
			}
		}
		return nullptr;
	}

	std::string_view SurfaceShaderNodeDef(SurfaceShader kind) {
		switch (kind) {
		case SurfaceShader::OpenPbr: return "ND_open_pbr_surface_surfaceshader";
		case SurfaceShader::StandardSurface: return "ND_standard_surface_surfaceshader";
		case SurfaceShader::GltfPbr: return "ND_gltf_pbr_surfaceshader";
		case SurfaceShader::UsdPreviewSurface: return "ND_UsdPreviewSurface_surfaceshader";
		case SurfaceShader::None: break;
		}
		return {};
	}

} // namespace slab::mg
