#include "SlabCore/MaterialSurfaceShaders.h"

#include <algorithm>
#include <array>
#include <optional>
#include <stdexcept>
#include <variant>
#include <vector>

#include "SlabCore/MaterialLibrary.h"
#include "SlabCore/MaterialLibraryFunctions.h"
#include "SlabCore/SlabKinds.h"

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
			// OP10.1: anisotropy (the ANISOTROPY Frame extension on the base) and the thin film (THIN_FILM).
			SurfaceShaderInputDef{ "specular_roughness_anisotropy", BaseType::Float, "0.0", "" },
			SurfaceShaderInputDef{ "geometry_tangent", BaseType::Vector3, "", "Tworld" },
			SurfaceShaderInputDef{ "thin_film_weight", BaseType::Float, "0.0", "" },
			SurfaceShaderInputDef{ "thin_film_thickness", BaseType::Float, "0.5", "" },
			SurfaceShaderInputDef{ "thin_film_ior", BaseType::Float, "1.4", "" },
			// OP10.5: the thin-walled subsurface (the DIFFUSE_TRANSMISSION Interior extension on the base); the radius is read and
			// means nothing on a thin wall.
			SurfaceShaderInputDef{ "subsurface_weight", BaseType::Float, "0", "" },
			SurfaceShaderInputDef{ "subsurface_color", BaseType::Color3, "0.8, 0.8, 0.8", "" },
			SurfaceShaderInputDef{ "subsurface_radius", BaseType::Float, "1.0", "" },
			SurfaceShaderInputDef{ "subsurface_radius_scale", BaseType::Color3, "1.0, 0.5, 0.25", "" },
			SurfaceShaderInputDef{ "subsurface_scatter_anisotropy", BaseType::Float, "0.0", "" },
			SurfaceShaderInputDef{ "geometry_thin_walled", BaseType::Boolean, "false", "" },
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
		SurfaceShaderInputDef{ "sheen_roughness", BaseType::Float, "0.3", "" }, SurfaceShaderInputDef{ "opacity", BaseType::Color3, "1, 1, 1", "" }, \
		SurfaceShaderInputDef{ "specular_anisotropy", BaseType::Float, "0", "" }, SurfaceShaderInputDef{ "specular_rotation", BaseType::Float, "0", "" }, \
		SurfaceShaderInputDef{ "tangent", BaseType::Vector3, "", "Tworld" }, SurfaceShaderInputDef{ "thin_film_thickness", BaseType::Float, "0", "" }, \
		SurfaceShaderInputDef{ "thin_film_IOR", BaseType::Float, "1.5", "" }, SurfaceShaderInputDef{ "coat_affect_color", BaseType::Float, "0", "" }, \
		SurfaceShaderInputDef{ "coat_affect_roughness", BaseType::Float, "0", "" },                                                       \
		SurfaceShaderInputDef{ "subsurface", BaseType::Float, "0", "" }, SurfaceShaderInputDef{ "subsurface_color", BaseType::Color3, "1, 1, 1", "" }, \
		SurfaceShaderInputDef{ "subsurface_radius", BaseType::Color3, "1, 1, 1", "" }, SurfaceShaderInputDef{ "subsurface_scale", BaseType::Float, "1", "" }, \
		SurfaceShaderInputDef{ "subsurface_anisotropy", BaseType::Float, "0", "" }, SurfaceShaderInputDef{ "thin_walled", BaseType::Boolean, "false", "" }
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
			Port Op1(const char* op, BaseType type, Port x) { return { b.Node(op, type, { Arg("in", x) }), 0 }; }
			Port Mul(BaseType type, Port x, Port y) { return Op2("multiply", type, x, y); }
			Port F(double v) { return b.Float(v); }

			// Replaces argument `name` of a call's arguments.
			static void SetArg(std::vector<Arg>& args, const char* name, Port value) {
				for (Arg& arg : args) {
					if (arg.name == name) {
						arg = Arg(name, value);
						return;
					}
				}
				args.emplace_back(name, value);
			}

			// An anisotropic GGX (alpha_x along `direction`, alpha_y across) as the ANISOTROPY Frame extension carries it (OP10.1),
			// exactly: KHR's lobe is alpha_t = mix(alpha_b, 1, s^2) along its direction over the closure's alpha_b, so the base
			// closure takes roughness sqrt(alpha_y) (set in its arguments as `roughness`) and the extension the strength
			// s = sqrt((alpha_x - alpha_y) / (1 - alpha_y)), alpha_x capped at 1. Applied by Anisotropy() after the base call.
			struct AnisotropicLobe {
				Port strength;
				Port direction;
			};
			AnisotropicLobe AnisotropyArgs(std::vector<Arg>& args, const char* roughness, Port alphaX, Port alphaY, Port direction) {
				const Port ax = Op2("min", BaseType::Float, alphaX, F(1.0));
				const Port ay = Op2("min", BaseType::Float, Op2("max", BaseType::Float, alphaY, F(1.0e-6)), ax);
				SetArg(args, roughness, Op1("sqrt", BaseType::Float, ay));
				const Port excess = Op2("max", BaseType::Float, Op2("subtract", BaseType::Float, ax, ay), F(0.0));
				const Port room = Op2("max", BaseType::Float, Op2("subtract", BaseType::Float, F(1.0), ay), F(1.0e-6));
				return { Op1("sqrt", BaseType::Float, Op2("divide", BaseType::Float, excess, room)), direction };
			}
			Port Anisotropy(Port surface, const AnisotropicLobe& lobe) {
				return { b.Extension(RegisteredExtensionNodeName(AnisotropyExtension().Name()), surface,
							 { Arg("strength", lobe.strength), Arg("direction", lobe.direction) }, node + "/anisotropy"),
					0 };
			}
			Port ThinFilm(Port surface, Port factor, Port thicknessNm, Port ior) {
				return { b.Extension(RegisteredExtensionNodeName(ThinFilmExtension().Name()), surface,
							 { Arg("factor", factor), Arg("thickness", thicknessNm), Arg("ior", ior) }, node + "/thin_film"),
					0 };
			}
			// The F82 Fresnel extension (OP10.2): a metal's edge tint over the surface, exponent 5.
			Port F82(Port surface, Port tint) {
				return { b.Extension(RegisteredExtensionNodeName(F82Extension().Name()), surface, { Arg("color82", tint), Arg("exponent", F(5.0)) },
							 node + "/edge_tint"),
					0 };
			}
			// The DIFFUSE_TRANSMISSION Interior extension (OP10.5) on the base closure: weight t of its diffuse goes through the surface
			// with colour `color` (Lambert across a thin wall), the rest reflects.
			Port DiffuseTransmission(Port surface, Port weight, Port color) {
				return { b.Extension(RegisteredExtensionNodeName(DiffuseTransmissionExtension().Name()), surface, { Arg("weight", weight), Arg("color", color) },
							 node + "/diffuse_transmission"),
					0 };
			}
			// The SUBSURFACE Interior extension (OP10.6) on the base closure: weight w of its diffuse is a volumetric subsurface of
			// multiple-scattering albedo `color`, mean free path `radius` (metres) and anisotropy g. The closure's diffuse albedo holds
			// the local fallback (mix(base, color, w)); the extension carries the medium for the path tracer's random walk.
			struct SubsurfaceArgs {
				Port weight, color, radius, anisotropy;
			};
			Port Subsurface(Port surface, const SubsurfaceArgs& a) {
				return { b.Extension(RegisteredExtensionNodeName(SubsurfaceExtension().Name()), surface,
							 { Arg("weight", a.weight), Arg("color", a.color), Arg("radius", a.radius), Arg("anisotropy", a.anisotropy) }, node + "/subsurface"),
					0 };
			}
			// Specular transmission (OP10.9) on the base closure: the SPECULAR_TRANSMISSION Interior extension (weight t of the diffuse
			// through the specular interface, tinted, with dispersion 20 / V_d) and, for a thick one, an INTERIOR (its volume:
			// absorption, scattering and anisotropy per metre; thin_walled clear) that makes it thick.
			struct TransmissionArgs {
				Port weight, color, dispersion;
				bool thick = false;
				std::optional<Port> absorption, scattering, anisotropy;
			};
			Port Transmission(Port surface, const TransmissionArgs& a) {
				surface = { b.Extension(RegisteredExtensionNodeName(SpecularTransmissionExtension().Name()), surface,
								{ Arg("weight", a.weight), Arg("color", a.color), Arg("dispersion", a.dispersion) }, node + "/transmission"),
					0 };
				if (!a.thick) return surface;
				std::vector<Arg> args{ Arg("thin_walled", F(0.0)) };
				if (a.absorption) args.emplace_back("absorption", *a.absorption);
				if (a.scattering) args.emplace_back("scattering", *a.scattering);
				if (a.anisotropy) args.emplace_back("anisotropy", *a.anisotropy);
				return { b.Extension(RegisteredExtensionNodeName(InteriorExtension().Name()), surface, std::move(args), node + "/volume"), 0 };
			}
			// The volume of a medium whose colour is `color` after `depth` metres (OpenPBR's transmission_color at transmission_depth):
			// sigma_t = -ln(color) / depth; `scatter` (the single-scattering albedo, W231) splits it into sigma_s = scatter sigma_t and
			// sigma_a = sigma_t - sigma_s.
			void TransmissionVolume(TransmissionArgs& t, Port color, Port depth, std::optional<Port> scatter, std::optional<Port> anisotropy) {
				const Port lnColor = Op1("ln", BaseType::Color3, Op2("max", BaseType::Color3, color, b.Color(1.0e-4, 1.0e-4, 1.0e-4)));
				const Port sigmaT = Op2("divide", BaseType::Color3, Mul(BaseType::Color3, lnColor, F(-1.0)), Op2("max", BaseType::Float, depth, F(1.0e-6)));
				if (scatter) {
					const Port sigmaS = Mul(BaseType::Color3, sigmaT, *scatter);
					t.scattering = sigmaS;
					t.absorption = Op2("subtract", BaseType::Color3, sigmaT, sigmaS);
					t.anisotropy = anisotropy;
				} else {
					t.absorption = sigmaT;
				}
			}
			// Whether a boolean input is a literal true (a connected one selects no structure: the graph cannot branch on it).
			bool LiteralTrue(const std::string& name) {
				const SurfaceShaderInput in = Get(name, BaseType::Boolean);
				return in.kind == SurfaceShaderInput::Kind::Literal && in.value.b;
			}
			Port Clamp01(BaseType type, Port x) { return Op2("min", type, Op2("max", type, x, F(0.0)), F(1.0)); }
			Port Mix(BaseType type, Port bg, Port fg, Port amount) {
				return { b.Node("mix", type, { Arg("bg", bg), Arg("fg", fg), Arg("mix", amount) }), 0 };
			}
			// F0 of a relative IOR n (either side): ((n - 1) / (n + 1))^2.
			Port IorF0(Port n) {
				const Port q = Op2("divide", BaseType::Float, Op2("subtract", BaseType::Float, n, F(1.0)), Op2("add", BaseType::Float, n, F(1.0)));
				return Mul(BaseType::Float, q, q);
			}
			// The world tangent: the shader's input when connected, else the geometry's (UV set 0).
			Port Tangent(const char* name) {
				if (Connected(name, BaseType::Vector3)) return P(name, BaseType::Vector3);
				return { b.Node("tangent", BaseType::Vector3, { Arg("space", Value::String("world")), Arg("index", Value::Integer(0)) }), 0 };
			}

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
				std::vector<Arg> baseArgs = Args({ { "base_weight", BaseType::Float }, { "base_color", BaseType::Color3 }, { "base_metalness", BaseType::Float },
					{ "base_diffuse_roughness", BaseType::Float }, { "specular_weight", BaseType::Float }, { "specular_color", BaseType::Color3 },
					{ "specular_roughness", BaseType::Float }, { "specular_ior", BaseType::Float }, { "emission_luminance", BaseType::Float },
					{ "emission_color", BaseType::Color3 }, { "geometry_normal", BaseType::Vector3, true } });
				// The coat over the base (OP10.2, OpenPBR 1.1 §5), by the coat's weight w: the base dielectric's IOR is relative to the
				// coat's, F0 = mix(F0(specular_ior), F0(specular_ior / coat_ior), w), passed on as the IOR with that F0; under a rough coat
				// the base roughens, r' = mix(r, min(1, r^4 + 2 x rc^4)^(1/4), w), x = 1 - min(coat_ior, 1 / coat_ior).
				const bool coat = Present("coat_weight", BaseType::Float, 0.0);
				std::optional<Port> roughness;
				if (coat) {
					const Port w = P("coat_weight", BaseType::Float);
					const Port ior = P("specular_ior", BaseType::Float);
					const Port coatIor = Op2("max", BaseType::Float, P("coat_ior", BaseType::Float), F(1.0e-3));
					const Port relative = Op2("divide", BaseType::Float, ior, coatIor);
					const Port inverse = Op2("divide", BaseType::Float, F(1.0), Op2("max", BaseType::Float, relative, F(1.0e-6)));
					const Port f0 = Mix(BaseType::Float, IorF0(Op2("max", BaseType::Float, ior, F(1.0))), IorF0(Op2("max", BaseType::Float, relative, inverse)), w);
					const Port root = Op1("sqrt", BaseType::Float, Op2("min", BaseType::Float, f0, F(0.9999)));
					SetArg(baseArgs, "specular_ior",
						Op2("divide", BaseType::Float, Op2("add", BaseType::Float, F(1.0), root), Op2("subtract", BaseType::Float, F(1.0), root)));
					if (Present("coat_roughness", BaseType::Float, 0.0)) {
						const Port r = P("specular_roughness", BaseType::Float);
						const Port rc = P("coat_roughness", BaseType::Float);
						const Port x = Op2("subtract", BaseType::Float, F(1.0), Op2("min", BaseType::Float, coatIor, Op2("divide", BaseType::Float, F(1.0), coatIor)));
						const Port r2 = Mul(BaseType::Float, r, r), c2 = Mul(BaseType::Float, rc, rc);
						const Port sum = Op2("add", BaseType::Float, Mul(BaseType::Float, r2, r2), Mul(BaseType::Float, Mul(BaseType::Float, F(2.0), x), Mul(BaseType::Float, c2, c2)));
						const Port roughened = Op1("sqrt", BaseType::Float, Op1("sqrt", BaseType::Float, Op2("min", BaseType::Float, sum, F(1.0))));
						roughness = Mix(BaseType::Float, r, roughened, w);
						SetArg(baseArgs, "specular_roughness", *roughness);
					}
				}
				// specular_roughness_anisotropy (OP10.1): OpenPBR's open_pbr_anisotropy, alpha_x = r^2 sqrt(2 / (1 + (1 - a)^2)) along
				// geometry_tangent and alpha_y = (1 - a) alpha_x.
				std::optional<AnisotropicLobe> anisotropy;
				if (Present("specular_roughness_anisotropy", BaseType::Float, 0.0) && library::GltfAnisotropyAvailable()) {
					const Port r = roughness ? *roughness : P("specular_roughness", BaseType::Float);
					const Port inv = Op2("subtract", BaseType::Float, F(1.0), P("specular_roughness_anisotropy", BaseType::Float));
					const Port denom = Op2("add", BaseType::Float, Mul(BaseType::Float, inv, inv), F(1.0));
					const Port ax = Mul(BaseType::Float, Mul(BaseType::Float, r, r), Op1("sqrt", BaseType::Float, Op2("divide", BaseType::Float, F(2.0), denom)));
					anisotropy = AnisotropyArgs(baseArgs, "specular_roughness", ax, Mul(BaseType::Float, inv, ax), Tangent("geometry_tangent"));
				}
				// Thin-walled subsurface (OP10.5, OpenPBR §7): the dielectric's diffuse is mix(diffuse(base), thin(S), w) where the thin
				// lobe reflects S (1 - g) / 2 and transmits S (1 + g) / 2 (S subsurface_color, w subsurface_weight, g the scatter
				// anisotropy; the radius means nothing on a thin wall). The DIFFUSE_TRANSMISSION extension takes t = w (1 + g) / 2 of the
				// closure's diffuse through with colour S (1 - metalness), and the base colour becomes the reflection over 1 - t, so the
				// fold's diffuse x (1 - t) is (1 - w) base + w S (1 - g) / 2. base_weight is folded into it (the metal's colour keeps
				// base_weight x base_color by the metalness mix, exact at metalness 0 and 1). A volumetric subsurface (no thin wall) is OP10.6.
				const bool thinWalled = LiteralTrue("geometry_thin_walled");
				std::optional<std::pair<Port, Port>> transmission;
				if (thinWalled && Present("subsurface_weight", BaseType::Float, 0.0) && library::DiffuseTransmissionAvailable()) {
					Get("subsurface_radius", BaseType::Float), Get("subsurface_radius_scale", BaseType::Color3);
					const Port w = Clamp01(BaseType::Float, P("subsurface_weight", BaseType::Float));
					const Port s = Op2("max", BaseType::Color3, P("subsurface_color", BaseType::Color3), b.Color(0.0, 0.0, 0.0));
					const Port g = Op2("min", BaseType::Float, Op2("max", BaseType::Float, P("subsurface_scatter_anisotropy", BaseType::Float), F(-1.0)), F(1.0));
					const Port forward = Mul(BaseType::Float, Op2("add", BaseType::Float, F(1.0), g), F(0.5));
					const Port backward = Mul(BaseType::Float, Op2("subtract", BaseType::Float, F(1.0), g), F(0.5));
					const Port t = Mul(BaseType::Float, w, forward);
					const Port metalness = P("base_metalness", BaseType::Float);
					const Port base = Mul(BaseType::Color3, P("base_color", BaseType::Color3), P("base_weight", BaseType::Float));
					const Port reflection = Op2("add", BaseType::Color3, Mul(BaseType::Color3, base, Op2("subtract", BaseType::Float, F(1.0), w)),
						Mul(BaseType::Color3, s, Mul(BaseType::Float, w, backward)));
					const Port diffuse = Op2("divide", BaseType::Color3, reflection, Op2("max", BaseType::Float, Op2("subtract", BaseType::Float, F(1.0), t), F(1.0e-4)));
					SetArg(baseArgs, "base_weight", F(1.0));
					SetArg(baseArgs, "base_color", Mix(BaseType::Color3, diffuse, base, metalness));
					transmission.emplace(t, Mul(BaseType::Color3, s, Op2("subtract", BaseType::Float, F(1.0), metalness)));
				}
				// Volumetric subsurface (OP10.6, OpenPBR §4.3: the dielectric base is mix(glossy-diffuse, subsurface, w)). The local fallback
				// is the base's diffuse with the subsurface's albedo mixed in, (1 - w) base_weight base_color + w S, kept by the metalness
				// mix for the metal (exact at metalness 0 and 1); the SUBSURFACE extension takes w (1 - metalness), S, the mean free path
				// subsurface_radius x subsurface_radius_scale and the scatter anisotropy, converted at encode (OpenPBR's §3.1.2).
				// transmission_weight, which OpenPBR puts above it: below.
				std::optional<SubsurfaceArgs> subsurface;
				if (!thinWalled && Present("subsurface_weight", BaseType::Float, 0.0) && library::SubsurfaceAvailable()) {
					const Port w = Clamp01(BaseType::Float, P("subsurface_weight", BaseType::Float));
					const Port s = Clamp01(BaseType::Color3, P("subsurface_color", BaseType::Color3));
					const Port metalness = P("base_metalness", BaseType::Float);
					const Port base = Mul(BaseType::Color3, P("base_color", BaseType::Color3), P("base_weight", BaseType::Float));
					SetArg(baseArgs, "base_weight", F(1.0));
					SetArg(baseArgs, "base_color", Mix(BaseType::Color3, Mix(BaseType::Color3, base, s, w), base, metalness));
					subsurface = SubsurfaceArgs{ Mul(BaseType::Float, w, Op2("subtract", BaseType::Float, F(1.0), metalness)), s,
						Mul(BaseType::Color3, P("subsurface_radius_scale", BaseType::Color3), P("subsurface_radius", BaseType::Float)),
						P("subsurface_scatter_anisotropy", BaseType::Float) };
				}
				// Transmission (OP10.9, OpenPBR §4.2's translucent base, mix(opaque base, translucent base, transmission_weight)): the
				// dielectric's share (1 - metalness) through the base's specular interface. Thin-walled (geometry_thin_walled), the BTDF is
				// tinted by transmission_color; thick, a volume of colour transmission_color after transmission_depth (with scattering
				// from transmission_scatter, W231), or the colour at the interface when the depth is 0. Dispersion
				// transmission_dispersion_scale x 20 / transmission_dispersion_abbe_number. A thick transmission under a volumetric
				// subsurface stays thin (three extensions would exceed the closure's two, W232).
				Get("transmission_color", BaseType::Color3), Get("transmission_depth", BaseType::Float), Get("transmission_scatter", BaseType::Color3),
					Get("transmission_scatter_anisotropy", BaseType::Float), Get("transmission_dispersion_abbe_number", BaseType::Float);
				std::optional<TransmissionArgs> specularTransmission;
				if (Present("transmission_weight", BaseType::Float, 0.0) && library::SpecularTransmissionAvailable()) {
					const Port metalness = P("base_metalness", BaseType::Float);
					const Port color = Clamp01(BaseType::Color3, P("transmission_color", BaseType::Color3));
					TransmissionArgs t{ Mul(BaseType::Float, Clamp01(BaseType::Float, P("transmission_weight", BaseType::Float)),
										   Op2("subtract", BaseType::Float, F(1.0), metalness)),
						color, F(0.0) };
					if (Present("transmission_dispersion_scale", BaseType::Float, 0.0)) {
						t.dispersion = Op2("divide", BaseType::Float, Mul(BaseType::Float, P("transmission_dispersion_scale", BaseType::Float), F(20.0)),
							Op2("max", BaseType::Float, P("transmission_dispersion_abbe_number", BaseType::Float), F(1.0e-3)));
					}
					t.thick = !thinWalled && !subsurface && library::InteriorAvailable();
					if (t.thick && Present("transmission_depth", BaseType::Float, 0.0)) {
						t.color = b.Color(1.0, 1.0, 1.0);
						std::optional<Port> scatter;
						if (Present("transmission_scatter", BaseType::Color3, 0.0)) scatter = Clamp01(BaseType::Color3, P("transmission_scatter", BaseType::Color3));
						TransmissionVolume(t, color, P("transmission_depth", BaseType::Float), scatter, P("transmission_scatter_anisotropy", BaseType::Float));
					}
					specularTransmission = t;
				}
				Port surface = Call("ND_br_open_pbr_base", std::move(baseArgs), "base");
				if (anisotropy) surface = Anisotropy(surface, *anisotropy);
				if (transmission && !specularTransmission) surface = DiffuseTransmission(surface, transmission->first, transmission->second);
				if (subsurface) surface = Subsurface(surface, *subsurface);
				if (specularTransmission) surface = Transmission(surface, *specularTransmission);
				// Inputs that only qualify others: read, so a document or network setting them alone is not refused for them.
				Get("geometry_tangent", BaseType::Vector3), Get("thin_film_thickness", BaseType::Float), Get("thin_film_ior", BaseType::Float);
				// The thin film (OP10.1): thin_film_weight, thin_film_thickness in micrometres, thin_film_ior; on the base, under the coat.
				if (Present("thin_film_weight", BaseType::Float, 0.0) && library::GltfIridescenceAvailable()) {
					surface = ThinFilm(surface, P("thin_film_weight", BaseType::Float), Mul(BaseType::Float, P("thin_film_thickness", BaseType::Float), F(1000.0)),
						P("thin_film_ior", BaseType::Float));
				}
				// A metal's specular_color is its F82 edge tint (OP10.2): mix(1, specular_color, base_metalness), so the dielectric share
				// keeps Schlick's edge (exact at metalness 0 and 1).
				if (Present("base_metalness", BaseType::Float, 0.0) && Present("specular_color", BaseType::Color3, 1.0) && library::F82Available()) {
					surface = F82(surface, Mix(BaseType::Color3, b.Color(1.0, 1.0, 1.0), P("specular_color", BaseType::Color3), P("base_metalness", BaseType::Float)));
				}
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
				std::vector<Arg> baseArgs = Args({ { "base", BaseType::Float }, { "base_color", BaseType::Color3 }, { "diffuse_roughness", BaseType::Float },
					{ "metalness", BaseType::Float }, { "specular", BaseType::Float }, { "specular_color", BaseType::Color3 },
					{ "specular_roughness", BaseType::Float }, { "specular_IOR", BaseType::Float }, { "emission", BaseType::Float },
					{ "emission_color", BaseType::Color3 }, { "normal", BaseType::Vector3, true } });
				// coat_affect_roughness and coat_affect_color (OP10.2), as MaterialX's standard_surface graph: the specular roughness
				// mix(r, 1, coat_affect_roughness coat coat_roughness), and the diffuse colour raised to 1 + coat coat_affect_color. The
				// base's colour is also its metal's, so the gamma applies by 1 - metalness (exact at metalness 0 and 1).
				const bool coat = Present("coat", BaseType::Float, 0.0);
				std::optional<Port> roughness;
				if (coat && Present("coat_affect_roughness", BaseType::Float, 0.0)) {
					const Port amount = Mul(BaseType::Float, Mul(BaseType::Float, P("coat_affect_roughness", BaseType::Float), P("coat", BaseType::Float)),
						P("coat_roughness", BaseType::Float));
					roughness = Mix(BaseType::Float, P("specular_roughness", BaseType::Float), F(1.0), amount);
					SetArg(baseArgs, "specular_roughness", *roughness);
				}
				if (coat && Present("coat_affect_color", BaseType::Float, 0.0)) {
					const Port c = Op2("min", BaseType::Float, Op2("max", BaseType::Float, P("coat", BaseType::Float), F(0.0)), F(1.0));
					const Port gamma = Op2("add", BaseType::Float, Mul(BaseType::Float, c, P("coat_affect_color", BaseType::Float)), F(1.0));
					const Port color = Op2("max", BaseType::Color3, P("base_color", BaseType::Color3), b.Color(0.0, 0.0, 0.0));
					const Port affected = Op2("power", BaseType::Color3, color, gamma);
					SetArg(baseArgs, "base_color", Mix(BaseType::Color3, affected, color, P("metalness", BaseType::Float)));
				}
				// specular_anisotropy and specular_rotation (OP10.1): MaterialX's roughness_anisotropy, alpha_x = min(r^2 / k, 1) and
				// alpha_y = r^2 k with k = sqrt(1 - min(a, 0.98)), along the tangent turned by specular_rotation x 360 degrees.
				std::optional<AnisotropicLobe> anisotropy;
				if (Present("specular_anisotropy", BaseType::Float, 0.0) && library::GltfAnisotropyAvailable()) {
					const Port r = roughness ? *roughness : P("specular_roughness", BaseType::Float);
					const Port r2 = Op2("max", BaseType::Float, Mul(BaseType::Float, r, r), F(1.0e-6));
					const Port a = Op2("max", BaseType::Float, P("specular_anisotropy", BaseType::Float), F(0.0));
					const Port aspect = Op1("sqrt", BaseType::Float, Op2("subtract", BaseType::Float, F(1.0), Op2("min", BaseType::Float, a, F(0.98))));
					Port direction = Tangent("tangent");
					if (Present("specular_rotation", BaseType::Float, 0.0)) {
						const Port angle = Mul(BaseType::Float, P("specular_rotation", BaseType::Float), F(6.283185307179586));
						const Port n = Connected("normal", BaseType::Vector3) ? P("normal", BaseType::Vector3)
							: Port{ b.Node("normal", BaseType::Vector3, { Arg("space", Value::String("world")) }), 0 };
						const Port across = Op2("crossproduct", BaseType::Vector3, n, direction);
						direction = Op2("add", BaseType::Vector3, Mul(BaseType::Vector3, direction, Op1("cos", BaseType::Float, angle)),
							Mul(BaseType::Vector3, across, Op1("sin", BaseType::Float, angle)));
					}
					anisotropy = AnisotropyArgs(baseArgs, "specular_roughness", Op2("divide", BaseType::Float, r2, aspect), Mul(BaseType::Float, r2, aspect), direction);
				}
				// Thin-walled subsurface (OP10.5): standard_surface's translucent_bsdf, mix(diffuse, translucent(subsurface_color),
				// subsurface), all of the subsurface weight through the surface: the DIFFUSE_TRANSMISSION extension with t = subsurface and
				// colour subsurface_color (1 - metalness), raised as the diffuse colour is by coat_affect_color. The radius, scale and
				// anisotropy mean nothing to the translucent lobe. A volumetric subsurface (no thin wall) is OP10.6.
				std::optional<std::pair<Port, Port>> transmission;
				if (LiteralTrue("thin_walled") && Present("subsurface", BaseType::Float, 0.0) && library::DiffuseTransmissionAvailable()) {
					Get("subsurface_radius", BaseType::Color3), Get("subsurface_scale", BaseType::Float), Get("subsurface_anisotropy", BaseType::Float);
					Port s = Op2("max", BaseType::Color3, P("subsurface_color", BaseType::Color3), b.Color(0.0, 0.0, 0.0));
					if (coat && Present("coat_affect_color", BaseType::Float, 0.0)) {
						const Port c = Op2("min", BaseType::Float, Op2("max", BaseType::Float, P("coat", BaseType::Float), F(0.0)), F(1.0));
						s = Op2("power", BaseType::Color3, s, Op2("add", BaseType::Float, Mul(BaseType::Float, c, P("coat_affect_color", BaseType::Float)), F(1.0)));
					}
					transmission.emplace(Clamp01(BaseType::Float, P("subsurface", BaseType::Float)),
						Mul(BaseType::Color3, s, Op2("subtract", BaseType::Float, F(1.0), P("metalness", BaseType::Float))));
				}
				// Volumetric subsurface (OP10.6): standard_surface's subsurface_bsdf, mix(diffuse, subsurface, subsurface). The local
				// fallback mixes subsurface_color (with coat_affect_color's gamma, as the diffuse colour) into the base's diffuse colour,
				// base x base_color, kept by the metalness mix for the metal; the SUBSURFACE extension takes subsurface x (1 - metalness),
				// the colour, the mean free path subsurface_radius x subsurface_scale and subsurface_anisotropy (OpenPBR's conversion,
				// as MaterialX's standard_surface_to_open_pbr maps the inputs).
				std::optional<SubsurfaceArgs> subsurface;
				if (!LiteralTrue("thin_walled") && Present("subsurface", BaseType::Float, 0.0) && library::SubsurfaceAvailable()) {
					Port s = Clamp01(BaseType::Color3, P("subsurface_color", BaseType::Color3));
					if (coat && Present("coat_affect_color", BaseType::Float, 0.0)) {
						const Port c = Op2("min", BaseType::Float, Op2("max", BaseType::Float, P("coat", BaseType::Float), F(0.0)), F(1.0));
						s = Op2("power", BaseType::Color3, s, Op2("add", BaseType::Float, Mul(BaseType::Float, c, P("coat_affect_color", BaseType::Float)), F(1.0)));
					}
					const Port w = Clamp01(BaseType::Float, P("subsurface", BaseType::Float));
					const Port metalness = P("metalness", BaseType::Float);
					const auto color = std::find_if(baseArgs.begin(), baseArgs.end(), [](const Arg& a) { return a.name == "base_color"; });
					const Port baseColor = color != baseArgs.end() && std::holds_alternative<Port>(color->value) ? std::get<Port>(color->value)
						: P("base_color", BaseType::Color3);
					const Port base = Mul(BaseType::Color3, baseColor, P("base", BaseType::Float));
					SetArg(baseArgs, "base", F(1.0));
					SetArg(baseArgs, "base_color", Mix(BaseType::Color3, Mix(BaseType::Color3, base, s, w), base, metalness));
					subsurface = SubsurfaceArgs{ Mul(BaseType::Float, w, Op2("subtract", BaseType::Float, F(1.0), metalness)), s,
						Mul(BaseType::Color3, P("subsurface_radius", BaseType::Color3), P("subsurface_scale", BaseType::Float)),
						P("subsurface_anisotropy", BaseType::Float) };
				}
				// Transmission (OP10.9; standard_surface's dielectric_transmission): as OpenPBR's (MaterialX's standard_surface_to_open_pbr):
				// transmission x (1 - metalness), transmission_color at transmission_depth, transmission_scatter (W231), and
				// transmission_dispersion the Abbe number (0 none). transmission_extra_roughness is read and not applied (W233).
				Get("transmission_color", BaseType::Color3), Get("transmission_depth", BaseType::Float), Get("transmission_scatter", BaseType::Color3),
					Get("transmission_scatter_anisotropy", BaseType::Float), Get("transmission_dispersion", BaseType::Float),
					Get("transmission_extra_roughness", BaseType::Float);
				std::optional<TransmissionArgs> specularTransmission;
				if (Present("transmission", BaseType::Float, 0.0) && library::SpecularTransmissionAvailable()) {
					const Port metalness = P("metalness", BaseType::Float);
					const Port color = Clamp01(BaseType::Color3, P("transmission_color", BaseType::Color3));
					TransmissionArgs t{ Mul(BaseType::Float, Clamp01(BaseType::Float, P("transmission", BaseType::Float)), Op2("subtract", BaseType::Float, F(1.0), metalness)),
						color, F(0.0) };
					if (Present("transmission_dispersion", BaseType::Float, 0.0)) {
						t.dispersion = Op2("divide", BaseType::Float, F(20.0), Op2("max", BaseType::Float, P("transmission_dispersion", BaseType::Float), F(1.0e-3)));
					}
					t.thick = !LiteralTrue("thin_walled") && !subsurface && library::InteriorAvailable();
					if (t.thick && Present("transmission_depth", BaseType::Float, 0.0)) {
						t.color = b.Color(1.0, 1.0, 1.0);
						std::optional<Port> scatter;
						if (Present("transmission_scatter", BaseType::Color3, 0.0)) scatter = Clamp01(BaseType::Color3, P("transmission_scatter", BaseType::Color3));
						TransmissionVolume(t, color, P("transmission_depth", BaseType::Float), scatter, P("transmission_scatter_anisotropy", BaseType::Float));
					}
					specularTransmission = t;
				}
				Port surface = Call("ND_br_standard_surface_base", std::move(baseArgs), "base");
				if (anisotropy) surface = Anisotropy(surface, *anisotropy);
				if (transmission && !specularTransmission) surface = DiffuseTransmission(surface, transmission->first, transmission->second);
				if (subsurface) surface = Subsurface(surface, *subsurface);
				if (specularTransmission) surface = Transmission(surface, *specularTransmission);
				Get("specular_rotation", BaseType::Float), Get("tangent", BaseType::Vector3), Get("thin_film_IOR", BaseType::Float);
				// thin_film_thickness (nm; 0, the default, is no film) and thin_film_IOR (OP10.1): a film of full factor on the base.
				if (Present("thin_film_thickness", BaseType::Float, 0.0) && library::GltfIridescenceAvailable()) {
					surface = ThinFilm(surface, F(1.0), P("thin_film_thickness", BaseType::Float), P("thin_film_IOR", BaseType::Float));
				}
				Get("coat_affect_color", BaseType::Float), Get("coat_affect_roughness", BaseType::Float);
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

			// brlib's br_usd_preview_surface_base (metallic workflow) or _specular_base, then _clearcoat (OP9.6).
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
