#include "SlabCore/MaterialLibrary.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

#include "SlabCore/MaterialLibraryFunctions.h"
#include "SlabCore/MaterialNodeDefs.h"
#include "SlabCore/MaterialProviders.h"
#include "SlabCore/MaterialReference.h"
#include "SlabCore/SlabKinds.h"

namespace slab::mg::library {

	namespace {

		using B = MaterialGraphBuilder;

		constexpr double kCoatThicknessMeters = 1.0e-3; // the old lowering's: the coat's tint is stated for 1 mm

		ValueType Plain(BaseType type) { return { type, Space::None }; }

		Value Color(const std::array<double, 3>& c) { return Value::Color3(c[0], c[1], c[2]); }

		double IorToF0(double ior) {
			const double safe = ior < 1.0 ? 1.0 : ior;
			const double f = (safe - 1.0) / (safe + 1.0);
			return f * f;
		}

		// A texture slot as the body reads it. An absent slot reads the family's canonical channels and colour space (the glTF
		// packing: metalness blue, roughness green, sheen roughness alpha; colour slots sRGB) at UV set 0, so it coalesces with
		// every member that binds the slot that way.
		TextureSlot Canonical(ColorSpace space, uint8_t c0, uint8_t c1 = 1, uint8_t c2 = 2, uint8_t c3 = 3) {
			TextureSlot s;
			s.colorSpace = space;
			s.channels = { c0, c1, c2, c3 };
			return s;
		}
		TextureSlot S(const TextureSlot& slot, const TextureSlot& canonical) { return slot.Present() ? slot : canonical; }
		// A colour slot's file read for its alpha (OpenPBRSurfaceArguments::coatWeightInColorAlpha).
		TextureSlot InAlpha(TextureSlot slot) {
			slot.channels = { 3, 1, 2, 3 };
			return slot;
		}

		// br_gltf_material's transform groups: the distinct KHR_texture_transforms of its present file slots, in
		// GltfTextureSlots order; group 0 is the first (identity when no slot is present). Every slot reads under its group's
		// parameters (uv_affine_* for group 0, uv<k>_affine_* for group k), an absent or procedural slot under group 0, so a material
		// whose slots share one transform builds the body it built before per-slot transforms.
		std::vector<GltfTextureTransform> GltfTransformGroups(const GltfMaterialArguments& g) {
			std::vector<GltfTextureTransform> groups;
			for (TextureSlot* slot : GltfTextureSlots(const_cast<GltfMaterialArguments&>(g))) {
				if (!slot->Present() || slot->procedural >= 0) continue;
				if (std::find(groups.begin(), groups.end(), slot->transform) == groups.end()) groups.push_back(slot->transform);
			}
			if (groups.empty()) groups.emplace_back();
			return groups;
		}
		std::string AffineName(size_t group, const char* suffix) {
			return (group == 0 ? std::string("uv_affine_") : "uv" + std::to_string(group) + "_affine_") + suffix;
		}

		// Builds the function body. Every texture slot that is a family argument is read whether or not it is bound, so the body
		// has one structure across the family; the normal and occlusion textures and the closures are structure.
		class Body {
		public:
			explicit Body(const OpenPBRSurfaceArguments& a, const GltfMaterialArguments* gltf = nullptr) : m_a(a), m_g(gltf) {}

			B fb;
			std::vector<std::pair<std::string, Port>> outputs;
			std::vector<std::pair<std::string, Value>> proceduralArguments; // the call's arguments for the procedural graphs' values

			// br_gltf_material's body (OP9.5). m_a is the material's GltfProxyArguments, which carry its textures, normal, UV
			// transform, alpha, glint and kind in br_openpbr_surface's form, so the texture reads, the normal decode and the glint
			// lattice are br_openpbr_surface's; the closures are brlib's glTF functions.
			void BuildGltf() {
				const GltfMaterialArguments& g = *m_g;
				const OpenPBRSurfaceArguments& a = m_a;
				const TextureSlot tBaseColor = S(g.baseColorTexture, Canonical(ColorSpace::SrgbRec709, 0, 1, 2, 3));
				const TextureSlot tMetallic = S(g.metallicTexture, Canonical(ColorSpace::Data, 2));
				const TextureSlot tRoughness = S(g.roughnessTexture, Canonical(ColorSpace::Data, 1));
				const TextureSlot tEmissive = S(g.emissiveTexture, Canonical(ColorSpace::SrgbRec709, 0, 1, 2));
				const TextureSlot tClearcoat = S(g.clearcoatTexture, Canonical(ColorSpace::Data, 0));
				const TextureSlot tClearcoatRoughness = S(g.clearcoatRoughnessTexture, Canonical(ColorSpace::Data, 1));
				const TextureSlot tSheenColor = S(g.sheenColorTexture, Canonical(ColorSpace::SrgbRec709, 0, 1, 2));
				const TextureSlot tSheenRoughness = S(g.sheenRoughnessTexture, Canonical(ColorSpace::Data, 3));
				m_groups = GltfTransformGroups(g);
				for (size_t k = 0; k < m_groups.size(); ++k) {
					m_affines.push_back(Affine(k));
				}
				const auto call = [&](const char* definition, std::vector<Arg> args, const char* name) {
					return B::Out(fb.Call(LibraryFunction(fb, definition), args, name));
				};

				const Port baseTexel = Image("base_color_file", tBaseColor);
				Port base = Mul(BaseType::Color3, P("base_color", BaseType::Color3, Value::Color3(1.0, 1.0, 1.0)), Rgb(baseTexel, tBaseColor));
				if (g.vertexColor) {
					base = Mul(BaseType::Color3, base, B::Out(fb.GeomProp("color0", BaseType::Color3, Value::Color3(1.0, 1.0, 1.0))));
				}

				Port surface;
				std::optional<Port> normal;
				if (g.unlit) {
					surface = call(kGltfUnlitFunction, { Arg("color", base) }, "unlit");
				} else {
					const Port metallic = Mul(BaseType::Float, P("metallic", BaseType::Float, Value::Float(1.0)),
						Channel(Image("metallic_file", tMetallic), tMetallic.channels[0]));
					const Port roughness = Mul(BaseType::Float, P("roughness", BaseType::Float, Value::Float(1.0)),
						Channel(Image("roughness_file", tRoughness), tRoughness.channels[0]));
					const Port emissive = Mul(BaseType::Color3, P("emissive", BaseType::Color3, Value::Color3(0.0, 0.0, 0.0)),
						Rgb(Image("emissive_file", tEmissive), tEmissive));
					const Port emissiveStrength = P("emissive_strength", BaseType::Float, Value::Float(1.0));
					const Port specular = P("specular", BaseType::Float, Value::Float(1.0));
					const Port specularColor = P("specular_color", BaseType::Color3, Value::Color3(1.0, 1.0, 1.0));
					const Port ior = P("ior", BaseType::Float, Value::Float(1.5));
					// BR_materials_subsurface (OP10.6): the dielectric's diffuse becomes the local fallback, the base colour mixed toward
					// the subsurface's albedo by w (1 - metallic) (exact at metallic 0 and 1); the extension carries the medium below.
					std::optional<Port> subsurfaceWeight;
					if (g.subsurface && SubsurfaceAvailable()) {
						subsurfaceWeight = Mul(BaseType::Float, P("subsurface_weight", BaseType::Float, Value::Float(0.0)),
							Op2("subtract", BaseType::Float, fb.Float(1.0), metallic));
						base = B::Out(fb.Node("mix", BaseType::Color3, { Arg("bg", base),
							Arg("fg", P("subsurface_color", BaseType::Color3, Value::Color3(0.8, 0.8, 0.8))), Arg("mix", *subsurfaceWeight) }));
					}
					if (a.normal.texture.Present()) {
						normal = Normal();
					}
					if (g.glint) {
						m_glintCoordinate = GlintCoordinate(tBaseColor);
					}
					if (!a.kindNode.empty()) {
						// The kind's Slab-role inputs take br_gltf_pbr_base's, from the function it is built on.
						const NodeId inputs = fb.Call(LibraryFunction(fb, kGltfBaseInputsFunction), { Arg("base_color", base), Arg("metallic", metallic), Arg("specular", specular),
							Arg("specular_color", specularColor), Arg("ior", ior), Arg("emissive", emissive), Arg("emissive_strength", emissiveStrength) }, "base inputs");
						surface = KindBase(B::Out(inputs, 0), B::Out(inputs, 1), roughness, B::Out(inputs, 2), normal);
					} else {
						std::vector<Arg> args{ Arg("base_color", base), Arg("metallic", metallic), Arg("roughness", roughness), Arg("specular", specular),
							Arg("specular_color", specularColor), Arg("ior", ior), Arg("emissive", emissive), Arg("emissive_strength", emissiveStrength) };
						if (normal) {
							args.emplace_back("normal", *normal);
						}
						if (g.glint) {
							args.emplace_back("glint", Value::Boolean(true));
							args.emplace_back("glint_density", P("glint_density", BaseType::Float, Value::Float(1.0e6)));
							args.emplace_back("glint_micro_roughness", P("glint_micro_roughness", BaseType::Float, Value::Float(0.02)));
							args.emplace_back("glint_filter_width", P("glint_filter_width", BaseType::Float, Value::Float(1.0)));
							args.emplace_back("glint_texcoord", *m_glintCoordinate);
						}
						surface = call(kGltfPbrBaseFunction, std::move(args), "base");
					}
					// KHR_materials_iridescence and KHR_materials_anisotropy (OP9.5b): extension nodes over the base, before the coat and
					// sheen, so they reach the base's closure only.
					if (g.iridescence && GltfIridescenceAvailable()) {
						Port factor = P("iridescence", BaseType::Float, Value::Float(0.0));
						if (g.iridescenceTexture.Present()) {
							factor = Mul(BaseType::Float, factor, Channel(Image("iridescence_file", g.iridescenceTexture), g.iridescenceTexture.channels[0]));
						}
						Port thickness = P("iridescence_thickness_max", BaseType::Float, Value::Float(400.0));
						if (g.iridescenceThicknessTexture.Present()) {
							const Port t = Channel(Image("iridescence_thickness_file", g.iridescenceThicknessTexture), g.iridescenceThicknessTexture.channels[0]);
							thickness = B::Out(fb.Node("mix", BaseType::Float,
								{ Arg("bg", P("iridescence_thickness_min", BaseType::Float, Value::Float(100.0))), Arg("fg", thickness), Arg("mix", t) }));
						}
						const Port ior = P("iridescence_ior", BaseType::Float, Value::Float(1.3));
						surface = B::Out(fb.Extension(RegisteredExtensionNodeName(ThinFilmExtension().Name()), surface,
							{ Arg("factor", factor), Arg("thickness", thickness), Arg("ior", ior) }, "iridescence"));
					}
					if (g.anisotropy && GltfAnisotropyAvailable()) {
						Port strength = P("anisotropy_strength", BaseType::Float, Value::Float(0.0));
						const Port c = P("anisotropy_cos", BaseType::Float, Value::Float(1.0));
						const Port s = P("anisotropy_sin", BaseType::Float, Value::Float(0.0));
						Port dx = c;
						Port dy = s;
						if (g.anisotropyTexture.Present()) {
							const TextureSlot& t = g.anisotropyTexture;
							const Port texel = Image("anisotropy_file", t);
							const auto signedChannel = [&](uint8_t channel) {
								return Op2("subtract", BaseType::Float, Mul(BaseType::Float, Channel(texel, channel), fb.Float(2.0)), fb.Float(1.0));
							};
							const Port tx = signedChannel(t.channels[0]);
							const Port ty = signedChannel(t.channels[1]);
							strength = Mul(BaseType::Float, strength, Channel(texel, t.channels[2]));
							dx = Op2("subtract", BaseType::Float, Mul(BaseType::Float, c, tx), Mul(BaseType::Float, s, ty));
							dy = Add(BaseType::Float, Mul(BaseType::Float, s, tx), Mul(BaseType::Float, c, ty));
						}
						const int32_t frameSet = static_cast<int32_t>(a.normal.texture.Present() ? a.normal.texture.uvSet
								: g.anisotropyTexture.Present()                                  ? g.anisotropyTexture.uvSet
																								 : 0u);
						const Port direction = Add(BaseType::Vector3, Mul(BaseType::Vector3, Geometric("tangent", frameSet), dx),
							Mul(BaseType::Vector3, Geometric("bitangent", frameSet), dy));
						surface = B::Out(fb.Extension(RegisteredExtensionNodeName(AnisotropyExtension().Name()), surface,
							{ Arg("strength", strength), Arg("direction", direction) }, "anisotropy"));
					}
					// KHR_materials_diffuse_transmission (OP10.5): the base closure's diffuse, partly through the surface. The extension's
					// colour is the dielectric's: 1 - metallic of it (the metal has no diffuse to transmit).
					if (g.diffuseTransmission && DiffuseTransmissionAvailable()) {
						Port weight = P("diffuse_transmission", BaseType::Float, Value::Float(0.0));
						if (g.diffuseTransmissionTexture.Present()) {
							weight = Mul(BaseType::Float, weight,
								Channel(Image("diffuse_transmission_file", g.diffuseTransmissionTexture), g.diffuseTransmissionTexture.channels[0]));
						}
						Port color = P("diffuse_transmission_color", BaseType::Color3, Value::Color3(1.0, 1.0, 1.0));
						if (g.diffuseTransmissionColorTexture.Present()) {
							color = Mul(BaseType::Color3, color,
								Rgb(Image("diffuse_transmission_color_file", g.diffuseTransmissionColorTexture), g.diffuseTransmissionColorTexture));
						}
						color = Mul(BaseType::Color3, color, Op2("subtract", BaseType::Float, fb.Float(1.0), metallic));
						surface = B::Out(fb.Extension(RegisteredExtensionNodeName(DiffuseTransmissionExtension().Name()), surface,
							{ Arg("weight", weight), Arg("color", color) }, "diffuse transmission"));
					}
					// KHR_materials_transmission and KHR_materials_volume (OP10.9): the dielectric's share of the base transmits through its
					// specular interface, tinted by the base colour (the extension's BTDF); a volume makes it thick, with its absorption.
					if (g.transmission && SpecularTransmissionAvailable()) {
						Port weight = P("transmission", BaseType::Float, Value::Float(0.0));
						if (g.transmissionTexture.Present()) {
							weight = Mul(BaseType::Float, weight, Channel(Image("transmission_file", g.transmissionTexture), g.transmissionTexture.channels[0]));
						}
						weight = Mul(BaseType::Float, weight, Op2("subtract", BaseType::Float, fb.Float(1.0), metallic));
						surface = B::Out(fb.Extension(RegisteredExtensionNodeName(SpecularTransmissionExtension().Name()), surface,
							{ Arg("weight", weight), Arg("color", base), Arg("dispersion", P("dispersion", BaseType::Float, Value::Float(0.0))) },
							"transmission"));
						if (!g.thinWalled && InteriorAvailable()) {
							surface = B::Out(fb.Extension(RegisteredExtensionNodeName(InteriorExtension().Name()), surface,
								{ Arg("absorption", P("volume_absorption", BaseType::Color3, Value::Color3(0.0, 0.0, 0.0))), Arg("thin_walled", fb.Float(0.0)) },
								"volume"));
						}
					}
					if (subsurfaceWeight) {
						surface = B::Out(fb.Extension(RegisteredExtensionNodeName(SubsurfaceExtension().Name()), surface,
							{ Arg("weight", *subsurfaceWeight), Arg("color", P("subsurface_color", BaseType::Color3, Value::Color3(0.8, 0.8, 0.8))),
								Arg("radius", P("subsurface_radius", BaseType::Color3, Value::Color3(1.0, 0.5, 0.25))),
								Arg("anisotropy", P("subsurface_anisotropy", BaseType::Float, Value::Float(0.0))) },
							"subsurface"));
					}
					if (g.clearcoat) {
						const Port weight = Mul(BaseType::Float, P("clearcoat", BaseType::Float, Value::Float(0.0)),
							Channel(Image("clearcoat_file", tClearcoat), tClearcoat.channels[0]));
						const Port rough = Mul(BaseType::Float, P("clearcoat_roughness", BaseType::Float, Value::Float(0.0)),
							Channel(Image("clearcoat_roughness_file", tClearcoatRoughness), tClearcoatRoughness.channels[0]));
						surface = call(kGltfClearcoatFunction, { Arg("base", surface), Arg("clearcoat", weight), Arg("clearcoat_roughness", rough) }, "clearcoat");
					}
					if (g.sheen) {
						const Port color = Mul(BaseType::Color3, P("sheen_color", BaseType::Color3, Value::Color3(0.0, 0.0, 0.0)),
							Rgb(Image("sheen_color_file", tSheenColor), tSheenColor));
						const Port rough = Mul(BaseType::Float, P("sheen_roughness", BaseType::Float, Value::Float(0.0)),
							Channel(Image("sheen_roughness_file", tSheenRoughness), tSheenRoughness.channels[0]));
						std::vector<Arg> args{ Arg("base", surface), Arg("sheen_color", color), Arg("sheen_roughness", rough) };
						if (normal && !g.clearcoat) {
							args.emplace_back("normal", *normal);
						}
						surface = call(kGltfSheenFunction, std::move(args), "sheen");
					}
				}

				std::optional<Port> coverageOutput;
				if (g.alphaMode != AlphaMode::Opaque) {
					const Port coverage = Mul(BaseType::Float, P("alpha", BaseType::Float, Value::Float(1.0)), Channel(baseTexel, tBaseColor.channels[3]));
					if (g.alphaMode == AlphaMode::Blend) {
						surface = B::Out(fb.Weight(surface, coverage, "coverage"));
					} else {
						coverageOutput = coverage;
					}
				}
				outputs.emplace_back("surface", surface);
				if (coverageOutput) {
					outputs.emplace_back("coverage", *coverageOutput);
				}
				if (!g.unlit && g.occlusionTexture.Present()) {
					const Port texel = Channel(Image("occlusion_file", g.occlusionTexture), g.occlusionTexture.channels[0]);
					outputs.emplace_back("occlusion", B::Out(fb.Node("mix", BaseType::Float,
						{ Arg("bg", fb.Float(1.0)), Arg("fg", texel), Arg("mix", P("occlusion_strength", BaseType::Float, Value::Float(1.0))) })));
				}
			}

			void Build() {
				const OpenPBRSurfaceArguments& a = m_a;
				const TextureSlot tBaseColor = S(a.baseColorTexture, Canonical(ColorSpace::SrgbRec709, 0, 1, 2, 3));
				const TextureSlot tMetalness = S(a.metalnessTexture, Canonical(ColorSpace::Data, 2));
				const TextureSlot tRoughness = S(a.roughnessTexture, Canonical(ColorSpace::Data, 1));
				const TextureSlot tEmission = S(a.emissionTexture, Canonical(ColorSpace::SrgbRec709, 0, 1, 2));
				const TextureSlot tCoatColor = S(a.coatColorTexture, a.absentCoatColor.value_or(Canonical(ColorSpace::SrgbRec709, 0, 1, 2)));
				const TextureSlot tCoatRoughness = S(a.coatRoughnessTexture, Canonical(ColorSpace::Data, 1));
				const TextureSlot tCoatWeight = a.coatWeightInColorAlpha ? InAlpha(tCoatColor) : S(a.coatWeightTexture, Canonical(ColorSpace::Data, 0));
				const char* coatWeightFile = a.coatWeightInColorAlpha ? "coat_color_file" : "coat_weight_file";
				const TextureSlot tFuzzColor = S(a.fuzzColorTexture, a.absentFuzzColor.value_or(Canonical(ColorSpace::SrgbRec709, 0, 1, 2)));
				const TextureSlot tFuzzRoughness = S(a.fuzzRoughnessTexture, Canonical(ColorSpace::Data, 3));
				const TextureSlot tFuzzWeight = a.fuzzWeightInColorAlpha ? InAlpha(tFuzzColor) : S(a.fuzzWeightTexture, Canonical(ColorSpace::Data, 0));
				const char* fuzzWeightFile = a.fuzzWeightInColorAlpha ? "fuzz_color_file" : "fuzz_weight_file";
				// The weight files stay parameters of the function when the colour's alpha is read (the call binds them; "" reads nothing).
				if (a.coatWeightInColorAlpha) File("coat_weight_file");
				if (a.fuzzWeightInColorAlpha) File("fuzz_weight_file");
				const TextureSlot tOpacity = S(a.opacityTexture, Canonical(ColorSpace::Data, 0));
				m_affines = { Affine(0) };
				if (a.heightTexture.Present() && !a.displacement && !a.objectTriplanar) {
					Parallax();
				}

				// Base colour B = base_color * texel.rgb * color0.
				const Port baseTexel = Image("base_color_file", tBaseColor);
				std::optional<Port> normal;
				Port baseRgb = Rgb(baseTexel, tBaseColor);
				if (a.innerLayerTexture.Present() && a.baseColorTexture.Present() && !a.objectTriplanar) {
					// The inner layer (OP11.5a): mix(texel.rgb, inner.rgb, 1 - texel.a). Its read needs the normal map first (the cover's
					// tilt), so programs with an inner layer read the normal here.
					if (a.normal.texture.Present()) {
						normal = Normal();
					}
					baseRgb = B::Out(fb.Node("mix", BaseType::Color3, { Arg("bg", baseRgb), Arg("fg", InnerLayer(tBaseColor, normal)),
						Arg("mix", Op2("subtract", BaseType::Float, fb.Float(1.0), Channel(baseTexel, tBaseColor.channels[3]))) }));
				}
				Port base = Mul(BaseType::Color3, P("base_color", BaseType::Color3, Value::Color3(0.8, 0.8, 0.8)), baseRgb);
				if (a.vertexColor) {
					const Port vc = B::Out(fb.GeomProp("color0", BaseType::Color3, Value::Color3(1.0, 1.0, 1.0)));
					base = Mul(BaseType::Color3, base, vc);
				}
				const Port metal = Mul(BaseType::Float, P("metalness", BaseType::Float, Value::Float(0.0)),
					Channel(Image("metalness_file", tMetalness), tMetalness.channels[0]));
				Port rough = Mul(BaseType::Float, P("roughness", BaseType::Float, Value::Float(0.5)),
					Channel(Image("roughness_file", tRoughness), tRoughness.channels[0]));
				Port dielectric = P("specular_f0", BaseType::Color3, Value::Color3(0.04, 0.04, 0.04));
				// OpenPBR's specular_weight as maps over the dielectric (OP11.4b): a scalar texture, and the normal map's alpha (the
				// normal is then read here, ahead of its usual place, so programs without the mask keep their node order).
				if (a.specularWeightTexture.Present()) {
					const TextureSlot& t = a.specularWeightTexture;
					dielectric = Mul(BaseType::Color3, dielectric, Channel(Image("specular_weight_file", t), t.channels[0]));
				}
				if (a.specularWeightFromNormalAlpha && a.normal.texture.Present() && !(a.objectTriplanar && !a.normal.objectSpace)) {
					if (!normal) {
						normal = Normal();
					}
					// 1 + amount * (alpha - 1): the amount is a value, so a host turns the mask off without another program.
					const Port amount = P("specular_normal_alpha_amount", BaseType::Float, Value::Float(1.0));
					const Port alphaLess1 = Op2("subtract", BaseType::Float, Channel(*m_normalTexel, 3), fb.Float(1.0));
					dielectric = Mul(BaseType::Color3, dielectric, Add(BaseType::Float, fb.Float(1.0), Mul(BaseType::Float, amount, alphaLess1)));
				}
				const Port metalScale = P("metal_f0_scale", BaseType::Float, Value::Float(1.0));
				const Port dielectricShare = Op2("subtract", BaseType::Float, fb.Float(1.0), metal);
				Port diffuse = Mul(BaseType::Color3, base, dielectricShare);
				// OpenPBR's optical inputs (D161), as the open_pbr_surface mapping lowers them (MaterialSurfaceShaders.cpp). The base's
				// colour stays the metal's F0; only the dielectric's diffuse changes.
				const bool optical = a.kindNode.empty();
				const auto sqrtOf = [&](Port in) { return B::Out(fb.Node("sqrt", BaseType::Float, { Arg("in", in) })); };
				std::optional<std::pair<Port, Port>> thinTransmission; // DIFFUSE_TRANSMISSION's weight and colour
				std::optional<Port> subsurfaceWeight;                  // SUBSURFACE's weight
				std::optional<Port> volumeColor;                       // SUBSURFACE's colour when maps make it (OP11.5a)
				if (optical && a.subsurface && a.thinWalled && DiffuseTransmissionAvailable()) {
					// Thin-walled (OpenPBR §7): the thin lobe reflects S (1 - g) / 2 and transmits S (1 + g) / 2 of weight w; the extension
					// takes t = w (1 + g) / 2 of the diffuse through, so the diffuse is ((1 - w) B + w S (1 - g) / 2) / (1 - t).
					const Port w = P("subsurface_weight", BaseType::Float, Value::Float(0.0));
					Port s = P("subsurface_color", BaseType::Color3, Value::Color3(0.8, 0.8, 0.8));
					if (a.subsurfaceColorFromBase) {
						s = Mul(BaseType::Color3, s, base);
					}
					if (a.subsurfaceColorTexture.Present()) {
						s = Mul(BaseType::Color3, s, Rgb(Image("subsurface_color_file", a.subsurfaceColorTexture), a.subsurfaceColorTexture));
					}
					const Port g = P("subsurface_anisotropy", BaseType::Float, Value::Float(0.0));
					const Port t = Mul(BaseType::Float, w, Mul(BaseType::Float, Add(BaseType::Float, fb.Float(1.0), g), fb.Float(0.5)));
					const Port back = Mul(BaseType::Float, Op2("subtract", BaseType::Float, fb.Float(1.0), g), fb.Float(0.5));
					const Port reflection = Add(BaseType::Color3, Mul(BaseType::Color3, base, Op2("subtract", BaseType::Float, fb.Float(1.0), w)),
						Mul(BaseType::Color3, s, Mul(BaseType::Float, w, back)));
					const Port thin = Op2("divide", BaseType::Color3, reflection,
						Op2("max", BaseType::Float, Op2("subtract", BaseType::Float, fb.Float(1.0), t), fb.Float(1.0e-4)));
					diffuse = Mul(BaseType::Color3, thin, dielectricShare);
					thinTransmission.emplace(t, Mul(BaseType::Color3, s, dielectricShare));
				} else if (optical && a.subsurface && !a.thinWalled && SubsurfaceAvailable()) {
					// Volumetric (OpenPBR §4.3): the local fallback mix(B, S, w) as the diffuse; the extension carries the medium.
					const Port w = P("subsurface_weight", BaseType::Float, Value::Float(0.0));
					Port s = P("subsurface_color", BaseType::Color3, Value::Color3(0.8, 0.8, 0.8));
					// OP11.5a (a skin's subsurface map): the colour from the base and a texture, as the thin-walled one takes them; the
					// fallback's colour and the medium's are the same.
					if (a.subsurfaceColorFromBase || a.subsurfaceColorTexture.Present()) {
						if (a.subsurfaceColorFromBase) {
							s = Mul(BaseType::Color3, s, base);
						}
						if (a.subsurfaceColorTexture.Present()) {
							s = Mul(BaseType::Color3, s, Rgb(Image("subsurface_color_file", a.subsurfaceColorTexture), a.subsurfaceColorTexture));
						}
						volumeColor = s;
					}
					diffuse = Mul(BaseType::Color3, B::Out(fb.Node("mix", BaseType::Color3, { Arg("bg", base), Arg("fg", s), Arg("mix", w) })), dielectricShare);
					subsurfaceWeight = Mul(BaseType::Float, w, dielectricShare);
				}
				// OpenPBR's coat over the base (OP10.2, OpenPBRSurfaceArguments::dielectricF0UnderCoat): the base's dielectric F0
				// against the coat and its roughening under a rough coat, both by the coat's weight.
				std::optional<Port> coatWeightEarly, coatRoughEarly;
				if (a.coat && a.dielectricF0UnderCoat) {
					coatWeightEarly = CoatWeight(tCoatWeight, coatWeightFile);
					coatRoughEarly = CoatRoughness(tCoatRoughness);
					const Port under = P("specular_f0_under_coat", BaseType::Color3, Value::Color3(0.0, 0.0, 0.0));
					dielectric = B::Out(fb.Node("mix", BaseType::Color3, { Arg("bg", dielectric), Arg("fg", under), Arg("mix", *coatWeightEarly) }));
					// x = 1 - min(eta, 1 / eta) = 2 sqrt(F0) / (1 + sqrt(F0)) from the coat's F0.
					const Port s = B::Out(fb.Node("sqrt", BaseType::Float, { Arg("in", P("coat_f0", BaseType::Float, Value::Float(IorToF0(1.6)))) }));
					const Port x = Op2("divide", BaseType::Float, Mul(BaseType::Float, fb.Float(2.0), s), Add(BaseType::Float, fb.Float(1.0), s));
					const Port r2 = Mul(BaseType::Float, rough, rough);
					const Port c2 = Mul(BaseType::Float, *coatRoughEarly, *coatRoughEarly);
					const Port sum = Add(BaseType::Float, Mul(BaseType::Float, r2, r2), Mul(BaseType::Float, Mul(BaseType::Float, fb.Float(2.0), x), Mul(BaseType::Float, c2, c2)));
					const Port r4 = Op2("min", BaseType::Float, sum, fb.Float(1.0));
					const Port roughened = B::Out(fb.Node("sqrt", BaseType::Float, { Arg("in", B::Out(fb.Node("sqrt", BaseType::Float, { Arg("in", r4) }))) }));
					rough = B::Out(fb.Node("mix", BaseType::Float, { Arg("bg", rough), Arg("fg", roughened), Arg("mix", *coatWeightEarly) }));
				}
				const Port f0 = B::Out(fb.Node("mix", BaseType::Color3, { Arg("bg", dielectric), Arg("fg", Mul(BaseType::Color3, base, metalScale)), Arg("mix", metal) }));
				const Port emission = Mul(BaseType::Color3, P("emission", BaseType::Color3, Value::Color3(0.0, 0.0, 0.0)),
					Rgb(Image("emission_file", tEmission), tEmission));

				if (!normal && a.normal.texture.Present()) {
					normal = Normal();
				}
				if (a.glint) {
					m_glintCoordinate = GlintCoordinate(tBaseColor);
				}

				// Anisotropy (D161): OpenPBR's alpha_x = r^2 sqrt(2 / (1 + (1 - a)^2)), alpha_y = (1 - a) alpha_x, carried exactly by the
				// ANISOTROPY extension (the base takes roughness sqrt(alpha_y), the extension s = sqrt((alpha_x - alpha_y) / (1 - alpha_y))).
				Port baseRough = rough;
				std::optional<std::pair<Port, Port>> anisotropy; // strength, direction
				if (optical && a.anisotropy && GltfAnisotropyAvailable()) {
					const Port inv = Op2("subtract", BaseType::Float, fb.Float(1.0), P("specular_roughness_anisotropy", BaseType::Float, Value::Float(0.0)));
					const Port denom = Add(BaseType::Float, Mul(BaseType::Float, inv, inv), fb.Float(1.0));
					const Port ax = Op2("min", BaseType::Float,
						Mul(BaseType::Float, Mul(BaseType::Float, rough, rough), sqrtOf(Op2("divide", BaseType::Float, fb.Float(2.0), denom))), fb.Float(1.0));
					const Port ay = Op2("min", BaseType::Float, Op2("max", BaseType::Float, Mul(BaseType::Float, inv, ax), fb.Float(1.0e-6)), ax);
					baseRough = sqrtOf(ay);
					const Port excess = Op2("max", BaseType::Float, Op2("subtract", BaseType::Float, ax, ay), fb.Float(0.0));
					const Port room = Op2("max", BaseType::Float, Op2("subtract", BaseType::Float, fb.Float(1.0), ay), fb.Float(1.0e-6));
					const int32_t frameSet = static_cast<int32_t>(a.normal.texture.Present() ? a.normal.texture.uvSet : 0u);
					const Port direction = Add(BaseType::Vector3,
						Mul(BaseType::Vector3, Geometric("tangent", frameSet), P("anisotropy_cos", BaseType::Float, Value::Float(1.0))),
						Mul(BaseType::Vector3, Geometric("bitangent", frameSet), P("anisotropy_sin", BaseType::Float, Value::Float(0.0))));
					anisotropy.emplace(sqrtOf(Op2("divide", BaseType::Float, excess, room)), direction);
				}

				Port surface;
				if (!a.kindNode.empty()) {
					surface = KindBase(diffuse, f0, rough, emission, normal);
				} else {
					std::vector<Arg> baseArgs{ Arg("diffuse_albedo", diffuse), Arg("f0", f0), Arg("roughness", baseRough),
						Arg("diffuse_roughness", P("diffuse_roughness", BaseType::Float, Value::Float(0.0))), Arg("emission", emission) };
					if (normal) {
						baseArgs.emplace_back("normal", *normal);
					}
					if (a.glint) {
						baseArgs.emplace_back("glint", Value::Boolean(true));
						baseArgs.emplace_back("glint_density", P("glint_density", BaseType::Float, Value::Float(1.0e6)));
						baseArgs.emplace_back("glint_micro_roughness", P("glint_micro_roughness", BaseType::Float, Value::Float(0.02)));
						baseArgs.emplace_back("glint_filter_width", P("glint_filter_width", BaseType::Float, Value::Float(1.0)));
						baseArgs.emplace_back("glint_texcoord", *m_glintCoordinate);
					}
					surface = B::Out(fb.Closure("br_slab", baseArgs, "base"));
				}
				// OpenPBR's metal edge tint (OP10.2): the F82 extension over the base, tint mix(1, specular_color, metalness), so a
				// dielectric keeps Schlick's edge.
				if (a.metalEdgeTint && F82Available()) {
					const Port tint = B::Out(fb.Node("mix", BaseType::Color3,
						{ Arg("bg", fb.Color(1.0, 1.0, 1.0)), Arg("fg", P("metal_edge_tint", BaseType::Color3, Value::Color3(1.0, 1.0, 1.0))), Arg("mix", metal) }));
					surface = B::Out(fb.Extension(RegisteredExtensionNodeName(F82Extension().Name()), surface,
						{ Arg("color82", tint), Arg("exponent", 5.0) }, "edge tint"));
				}
				// The optical extensions on the base closure (D161), in the open_pbr_surface mapping's order. The transmission takes the
				// Interior slot from a thin-walled subsurface; a thick one under a volumetric subsurface stays thin (W232).
				if (anisotropy) {
					surface = B::Out(fb.Extension(RegisteredExtensionNodeName(AnisotropyExtension().Name()), surface,
						{ Arg("strength", anisotropy->first), Arg("direction", anisotropy->second) }, "anisotropy"));
				}
				const bool specularTransmission = optical && a.transmission && SpecularTransmissionAvailable();
				if (thinTransmission && !specularTransmission) {
					surface = B::Out(fb.Extension(RegisteredExtensionNodeName(DiffuseTransmissionExtension().Name()), surface,
						{ Arg("weight", thinTransmission->first), Arg("color", thinTransmission->second) }, "diffuse transmission"));
				}
				if (subsurfaceWeight) {
					surface = B::Out(fb.Extension(RegisteredExtensionNodeName(SubsurfaceExtension().Name()), surface,
						{ Arg("weight", *subsurfaceWeight), Arg("color", volumeColor ? *volumeColor : P("subsurface_color", BaseType::Color3, Value::Color3(0.8, 0.8, 0.8))),
							Arg("radius", P("subsurface_radius", BaseType::Color3, Value::Color3(1.0, 0.5, 0.25))),
							Arg("anisotropy", P("subsurface_anisotropy", BaseType::Float, Value::Float(0.0))) },
						"subsurface"));
				}
				if (specularTransmission) {
					const Port weight = Mul(BaseType::Float, P("transmission_weight", BaseType::Float, Value::Float(0.0)), dielectricShare);
					surface = B::Out(fb.Extension(RegisteredExtensionNodeName(SpecularTransmissionExtension().Name()), surface,
						{ Arg("weight", weight), Arg("color", P("transmission_color", BaseType::Color3, Value::Color3(1.0, 1.0, 1.0))),
							Arg("dispersion", P("transmission_dispersion", BaseType::Float, Value::Float(0.0))) },
						"transmission"));
					if (!a.thinWalled && !subsurfaceWeight && InteriorAvailable()) {
						std::vector<Arg> volume{ Arg("thin_walled", fb.Float(0.0)) };
						if (a.transmissionVolume) {
							volume.emplace_back("absorption", P("transmission_absorption", BaseType::Color3, Value::Color3(0.0, 0.0, 0.0)));
							volume.emplace_back("scattering", P("transmission_scattering", BaseType::Color3, Value::Color3(0.0, 0.0, 0.0)));
							volume.emplace_back("anisotropy", P("transmission_anisotropy", BaseType::Float, Value::Float(0.0)));
						}
						surface = B::Out(fb.Extension(RegisteredExtensionNodeName(InteriorExtension().Name()), surface, std::move(volume), "volume"));
					}
				}
				if (optical && a.thinFilm && GltfIridescenceAvailable()) {
					surface = B::Out(fb.Extension(RegisteredExtensionNodeName(ThinFilmExtension().Name()), surface,
						{ Arg("factor", P("thin_film_weight", BaseType::Float, Value::Float(0.0))),
							Arg("thickness", P("thin_film_thickness", BaseType::Float, Value::Float(500.0))),
							Arg("ior", P("thin_film_ior", BaseType::Float, Value::Float(1.4))) },
						"thin film"));
				}

				if (a.coat) {
					const Port coatF0 = Mul(BaseType::Color3, fb.Color(1.0, 1.0, 1.0), P("coat_f0", BaseType::Float, Value::Float(IorToF0(1.6))));
					const Port coatColor = Mul(BaseType::Color3, P("coat_color", BaseType::Color3, Value::Color3(1.0, 1.0, 1.0)),
						Rgb(Image("coat_color_file", tCoatColor), tCoatColor));
					const Port coatTransmittance = B::Out(fb.Node("power", BaseType::Color3, { Arg("in1", coatColor), Arg("in2", 0.5) })); // sqrt: stdlib has no colour sqrt
					const Port coatRough = coatRoughEarly ? *coatRoughEarly : CoatRoughness(tCoatRoughness);
					const Port coat = B::Out(fb.Closure("br_slab",
						{ Arg("diffuse_albedo", Value::Color3(0.0, 0.0, 0.0)), Arg("f0", coatF0), Arg("roughness", coatRough), Arg("medium", Value::Boolean(true)),
							Arg("medium_transmittance", coatTransmittance), Arg("medium_distance", kCoatThicknessMeters) },
						"coat"));
					const Port coatWeight = coatWeightEarly ? *coatWeightEarly : CoatWeight(tCoatWeight, coatWeightFile);
					surface = B::Out(fb.Layer(B::Out(fb.Weight(coat, coatWeight, "coat weight")), surface, kCoatThicknessMeters, 1.0, "coat layer"));
				}

				if (a.fuzz) {
					const Port fuzzColor = Mul(BaseType::Color3, P("fuzz_color", BaseType::Color3, Value::Color3(1.0, 1.0, 1.0)),
						Rgb(Image("fuzz_color_file", tFuzzColor), tFuzzColor));
					const Port fuzzRough = Mul(BaseType::Float, P("fuzz_roughness", BaseType::Float, Value::Float(0.5)),
						Channel(Image("fuzz_roughness_file", tFuzzRoughness), tFuzzRoughness.channels[0]));
					// The fibres reflect at most what reaches them: colour times texel clamped to [0, 1] (the lowering's rule).
					const Port fuzzAlbedo = B::Out(fb.Node("clamp", BaseType::Color3, { Arg("in", fuzzColor), Arg("low", fb.Color(0.0, 0.0, 0.0)), Arg("high", fb.Color(1.0, 1.0, 1.0)) }));
					std::vector<Arg> fuzzArgs{ Arg("color", fuzzAlbedo), Arg("roughness", fuzzRough) };
					if (normal && !a.coat) {
						fuzzArgs.emplace_back("normal", *normal);
					}
					const Port fuzz = B::Out(fb.Closure("br_fuzz", fuzzArgs, "fuzz"));
					const Port fuzzWeight = Mul(BaseType::Float, P("fuzz_weight", BaseType::Float, Value::Float(0.0)),
						Channel(Image(fuzzWeightFile, tFuzzWeight), tFuzzWeight.channels[0]));
					surface = B::Out(fb.Layer(B::Out(fb.Weight(fuzz, fuzzWeight, "fuzz weight")), surface, 0.0, 1.0, "fuzz layer"));
				}

				std::optional<Port> unmarchedCoverage;
				if (a.alphaMode != AlphaMode::Opaque) {
					const Port opacity = P("opacity", BaseType::Float, Value::Float(1.0));
					Port coverage = opacity;
					if (a.coverageFromBaseAlpha) {
						coverage = Mul(BaseType::Float, coverage, Channel(baseTexel, tBaseColor.channels[3]));
					}
					coverage = Mul(BaseType::Float, coverage, Channel(Image("opacity_file", tOpacity), tOpacity.channels[0]));
					// Blend weighs the surface by its coverage. Mask does not: a pixel that passes the alpha test is opaque, so the
					// surface keeps weight 1 and the coverage is its own output, which the alpha tests read.
					if (a.alphaMode == AlphaMode::Blend) {
						surface = B::Out(fb.Weight(surface, coverage, "coverage"));
					} else {
						unmarchedCoverage = coverage;
					}
					// Parallax is a surface-stage node: the coverage slice (alpha tests, shadows) reads the textures at the unmarched
					// coordinate, as rasterisation does, so the coverage is its own output.
					if (m_parallax) {
						Port c = opacity;
						if (a.coverageFromBaseAlpha) {
							c = Mul(BaseType::Float, c, Channel(Image("base_color_file", tBaseColor, false), tBaseColor.channels[3]));
						}
						unmarchedCoverage = Mul(BaseType::Float, c, Channel(Image("opacity_file", tOpacity, false), tOpacity.channels[0]));
					}
				} else if (m_parallax && (a.coat || a.fuzz)) {
					// D183: an opaque surface covers fully, but without a coverage output the slice analysis takes the root coverage
					// through the coat's and fuzz's weights, which read the marched coordinate (a surface-stage node). Say it is 1.
					unmarchedCoverage = fb.Float(1.0);
				}
				outputs.emplace_back("surface", surface);
				if (unmarchedCoverage) {
					outputs.emplace_back("coverage", *unmarchedCoverage);
				}

				if (a.heightTexture.Present() && a.displacement) {
					outputs.emplace_back("displacement", Displacement());
				}

				if (a.occlusionTexture.Present()) {
					const Port texel = Channel(Image("occlusion_file", a.occlusionTexture), a.occlusionTexture.channels[0]);
					const Port occlusion = B::Out(fb.Node("mix", BaseType::Float,
						{ Arg("bg", fb.Float(1.0)), Arg("fg", texel), Arg("mix", P("occlusion_strength", BaseType::Float, Value::Float(1.0))) }));
					outputs.emplace_back("occlusion", occlusion);
				}
			}

		private:
			// The base as a registered kind's closure (stage 4e): each Slab-role input of its schema takes the base's value, as the
			// fixed path's FromBase reads the base Slab closure; F90 is the derived default; Record inputs are parameters kind_<input>.
			// An unset normal is the geometric one.
			Port KindBase(Port diffuse, Port f0, Port rough, Port emission, const std::optional<Port>& normal) {
				const KindSchemaId id = FindKindSchema(m_a.kindNode);
				if (id == kInvalid) {
					throw std::invalid_argument("br_openpbr_surface: no closure kind schema for node " + m_a.kindNode);
				}
				const KindSchema& schema = GetKindSchema(id);
				bool glint = false;
				std::vector<Arg> args;
				for (const KindSchemaInput& in : schema.inputs) {
					switch (in.role) {
					case KindInputRole::DiffuseAlbedo: args.emplace_back(in.name, diffuse); break;
					case KindInputRole::F0: args.emplace_back(in.name, f0); break;
					case KindInputRole::F90: args.emplace_back(in.name, Value::Color3(1.0, 1.0, 1.0)); break;
					case KindInputRole::Roughness: args.emplace_back(in.name, rough); break;
					case KindInputRole::DiffuseRoughness: args.emplace_back(in.name, P("diffuse_roughness", BaseType::Float, Value::Float(0.0))); break;
					case KindInputRole::Emission: args.emplace_back(in.name, emission); break;
					case KindInputRole::Normal: args.emplace_back(in.name, normal ? *normal : fb.Geomprop("Nworld")); break;
					case KindInputRole::Glint:
						glint = true;
						args.emplace_back(in.name, Value::Boolean(m_a.glint));
						break;
					case KindInputRole::GlintDensity:
						if (m_a.glint) {
							args.emplace_back(in.name, P("glint_density", BaseType::Float, Value::Float(1.0e6)));
						}
						break;
					case KindInputRole::GlintMicroRoughness:
						if (m_a.glint) {
							args.emplace_back(in.name, P("glint_micro_roughness", BaseType::Float, Value::Float(0.02)));
						}
						break;
					case KindInputRole::GlintFilterWidth:
						if (m_a.glint) {
							args.emplace_back(in.name, P("glint_filter_width", BaseType::Float, Value::Float(1.0)));
						}
						break;
					case KindInputRole::GlintTexcoord:
						if (m_a.glint) {
							args.emplace_back(in.name, *m_glintCoordinate);
						}
						break;
					case KindInputRole::Record: args.emplace_back(in.name, P("kind_" + in.name, in.type.base, in.defaultValue)); break;
					default: break; // a medium: the base has none
					}
				}
				if (m_a.glint && !glint) {
					throw std::invalid_argument("br_openpbr_surface: kind " + schema.node + " has no glint inputs");
				}
				return B::Out(fb.Closure(schema.node, args, "base"));
			}

			Port P(const std::string& name, BaseType type, Value defaultValue, bool uniform = false) {
				return fb.Parameter(name, Plain(type), std::move(defaultValue), uniform);
			}
			// The coat's weight and roughness, parameter times texel (OpenPBR's surface; built before the base when the coat changes it).
			Port CoatWeight(const TextureSlot& t, const char* file) {
				return Mul(BaseType::Float, P("coat_weight", BaseType::Float, Value::Float(0.0)), Channel(Image(file, t), t.channels[0]));
			}
			Port CoatRoughness(const TextureSlot& t) {
				return Mul(BaseType::Float, P("coat_roughness", BaseType::Float, Value::Float(0.0)), Channel(Image("coat_roughness_file", t), t.channels[0]));
			}
			Port Op2(const char* op, BaseType type, Port a, Port b) { return B::Out(fb.Node(op, type, { Arg("in1", a), Arg("in2", b) })); }
			Port Mul(BaseType type, Port a, Port b) { return Op2("multiply", type, a, b); }
			Port Add(BaseType type, Port a, Port b) { return Op2("add", type, a, b); }
			Port Channel(Port color4, uint8_t channel) {
				return B::Out(fb.Node("extract", BaseType::Float, { Arg("in", color4), Arg("index", Value::Integer(channel > 3 ? 3 : channel)) }));
			}
			Port Rgb(Port color4, const TextureSlot& slot) {
				return B::Out(fb.Node("combine3", BaseType::Color3,
					{ Arg("in1", Channel(color4, slot.channels[0])), Arg("in2", Channel(color4, slot.channels[1])), Arg("in3", Channel(color4, slot.channels[2])) }));
			}

			// The transformed coordinate of a UV set, built once per set: x' = a0 x + a1 y + a2, y' = a3 x + a4 y + a5 in MaterialX
			// space, from parameters, so it is affine in one UV set with uniform coefficients (coverage class 1). The height's UV set
			// reads the marched coordinate unless `marched` is false.
			// (br_gltf_material: under transform group `group`.)
			Port Coordinate(uint32_t uvSet, bool marched = true, uint32_t group = 0) {
				if (marched && m_parallax && uvSet == m_parallaxSet) {
					return *m_parallax;
				}
				if (const auto it = m_coordinates.find({ uvSet, group }); it != m_coordinates.end()) {
					return it->second;
				}
				const std::array<Port, 6>& m_affine = m_affines[group];
				const Port uv = B::Out(fb.Node("texcoord", BaseType::Vector2, { Arg("index", Value::Integer(static_cast<int32_t>(uvSet))) }));
				const Port x = B::Out(fb.Node("extract", BaseType::Float, { Arg("in", uv), Arg("index", Value::Integer(0)) }));
				const Port y = B::Out(fb.Node("extract", BaseType::Float, { Arg("in", uv), Arg("index", Value::Integer(1)) }));
				const Port u = Add(BaseType::Float, Add(BaseType::Float, Mul(BaseType::Float, x, m_affine[0]), Mul(BaseType::Float, y, m_affine[1])), m_affine[2]);
				const Port v = Add(BaseType::Float, Add(BaseType::Float, Mul(BaseType::Float, x, m_affine[3]), Mul(BaseType::Float, y, m_affine[4])), m_affine[5]);
				const Port c = B::Out(fb.Node("combine2", BaseType::Vector2, { Arg("in1", u), Arg("in2", v) }));
				m_coordinates.emplace(std::pair{ uvSet, group }, c);
				return c;
			}

			// Transform group `group`'s parameters, x' = a0 x + a1 y + a2, y' = a3 x + a4 y + a5 (identity defaults).
			std::array<Port, 6> Affine(size_t group) {
				return { P(AffineName(group, "u"), BaseType::Float, Value::Float(1.0)), P(AffineName(group, "v"), BaseType::Float, Value::Float(0.0)),
					P(AffineName(group, "offset_u"), BaseType::Float, Value::Float(0.0)), P(AffineName(group, "x"), BaseType::Float, Value::Float(0.0)),
					P(AffineName(group, "y"), BaseType::Float, Value::Float(1.0)), P(AffineName(group, "offset_v"), BaseType::Float, Value::Float(0.0)) };
			}

			// A slot's transform group: its KHR_texture_transform's (br_gltf_material); group 0 for an absent or procedural slot
			// and for br_openpbr_surface's reads.
			uint32_t GroupOf(const TextureSlot& slot) const {
				if (!m_g || !slot.Present() || slot.procedural >= 0) return 0;
				const auto it = std::find(m_groups.begin(), m_groups.end(), slot.transform);
				return it == m_groups.end() ? 0u : static_cast<uint32_t>(it - m_groups.begin());
			}

			// A colour-4 sample of the slot's file parameter (an absent slot arrives as its canonical slot). A parameter is declared
			// once and shared by every read of it.
			Port Image(const std::string& fileParameter, const TextureSlot& slot, bool marched = true) {
				if (m_g && slot.procedural >= 0) {
					return ProceduralTexel(slot);
				}
				if (m_a.objectTriplanar) {
					return Triplanar(fileParameter, slot);
				}
				std::string name = fileParameter.substr(0, fileParameter.size() - 5);
				if (!marched && m_parallax && slot.uvSet == m_parallaxSet) {
					name += " unmarched";
				}
				return ImageAt(fileParameter, slot, Coordinate(slot.uvSet, marched, GroupOf(slot)), std::move(name));
			}

			// KHR_texture_procedurals (OP9.5c): a glTF slot bound to a procedural graph's output reads that output as its texel, a
			// colour 4 as the slot's channels select from: a float splatted to every channel, colour 3 and vector 3 with alpha 1,
			// vector 2 with blue 0 and alpha 1. The graph's nodes are structure (built in the body once per graph and output), its
			// numbers and files parameters of the function (proceduralArguments), so materials whose graphs differ in values
			// alone share a program. Its texture coordinates are its own (texcoord nodes): KHR_texture_transform and the slot's UV
			// set do not apply, as the extension says.
			Port ProceduralTexel(const TextureSlot& slot) {
				const std::string key = std::to_string(slot.procedural) + "/" + slot.proceduralOutput;
				if (const auto it = m_procedurals.find(key); it != m_procedurals.end()) {
					return it->second;
				}
				if (static_cast<size_t>(slot.procedural) >= m_g->procedurals.size()) {
					throw std::invalid_argument("br_gltf_material: procedural " + std::to_string(slot.procedural) + " is out of range");
				}
				const ProceduralGraph& graph = m_g->procedurals[slot.procedural];
				const std::string prefix = "procedural" + std::to_string(slot.procedural) + "_";
				const ProceduralPort out = BuildProceduralOutput(fb, graph, slot.proceduralOutput, "procedural " + std::to_string(slot.procedural) + "/",
					[&](const std::string& name, const Value& value) {
						const std::string parameter = prefix + name;
						if (const auto it = m_proceduralParameters.find(parameter); it != m_proceduralParameters.end()) {
							return it->second;
						}
						const bool file = value.type == BaseType::Filename;
						const Port port = P(parameter, value.type, file ? Value::Filename("") : Value::Of(value.type), file);
						m_proceduralParameters.emplace(parameter, port);
						proceduralArguments.emplace_back(parameter, value);
						return port;
					});
				const auto at = [&](uint32_t i) { return B::Out(fb.Node("extract", BaseType::Float, { Arg("in", out.port), Arg("index", Value::Integer(static_cast<int32_t>(i))) })); };
				Port r, g, b, a;
				switch (out.type) {
				case BaseType::Float: r = g = b = a = out.port; break;
				case BaseType::Vector2: r = at(0); g = at(1); b = fb.Float(0.0); a = fb.Float(1.0); break;
				case BaseType::Color3:
				case BaseType::Vector3: r = at(0); g = at(1); b = at(2); a = fb.Float(1.0); break;
				case BaseType::Color4:
				case BaseType::Vector4: r = at(0); g = at(1); b = at(2); a = at(3); break;
				default:
					throw std::invalid_argument("br_gltf_material: procedural '" + graph.name + "' output '" + slot.proceduralOutput + "' is a " +
						TypeName(out.type) + ", not a float, colour or vector");
				}
				const Port texel = B::Out(fb.Node("combine4", BaseType::Color4, { Arg("in1", r), Arg("in2", g), Arg("in3", b), Arg("in4", a) }));
				m_procedurals.emplace(key, texel);
				return texel;
			}

			Port ImageAt(const std::string& fileParameter, const TextureSlot& slot, Port coordinate, std::string name) {
				const std::vector<Arg> args{ Arg("file", File(fileParameter)), Arg("texcoord", coordinate) };
				return B::Out(fb.NodeByDef(FindNodeDef("ND_image_color4"), args, std::move(name), slot.colorSpace));
			}

			// Object triplanar (stage 4d): br_object_triplanar of the slot's file at the geometric Pobject and Nobject (the
			// function's defaultgeomprops), in the slot's colour space. One call per file.
			Port Triplanar(const std::string& fileParameter, const TextureSlot& slot) {
				if (const auto it = m_triplanar.find(fileParameter); it != m_triplanar.end()) {
					return it->second;
				}
				const FileColorSpace space{ "file", slot.colorSpace };
				const uint32_t fn = LibraryFunction(fb, kObjectTriplanarFunction, std::span<const FileColorSpace>(&space, 1));
				const Port texel = B::Out(fb.Call(fn, { Arg("file", File(fileParameter)), Arg("density", Density()) },
					fileParameter.substr(0, fileParameter.size() - 5) + " triplanar"));
				m_triplanar.emplace(fileParameter, texel);
				return texel;
			}

			// The glint lattice's coordinate (stage 4g), where the fixed path lays it: the base colour's UV set under the UV transform,
			// unmarched (GetGlintUvSample; an absent base colour reads UV set 0), or under object triplanar the dominant axis's
			// projection of the object position times the density (ObjectSurfaceProjection: (y, z) where |n.x| is largest, else
			// (z, x) where |n.y| >= |n.z|, else (x, y)), in D3D texture space, so stated here in MaterialX space as (u, 1 - v).
			Port GlintCoordinate(const TextureSlot& base) {
				if (!m_a.objectTriplanar) {
					return Coordinate(base.uvSet, false, GroupOf(base));
				}
				const Port p = Mul(BaseType::Vector3, fb.Geomprop("Pobject"), Density());
				const Port n = B::Out(fb.Node("absval", BaseType::Vector3, { Arg("in", fb.Geomprop("Nobject")) }));
				const auto at = [&](Port v, int32_t i) { return B::Out(fb.Node("extract", BaseType::Float, { Arg("in", v), Arg("index", Value::Integer(i)) })); };
				const Port px = at(p, 0), py = at(p, 1), pz = at(p, 2), ax = at(n, 0), ay = at(n, 1), az = at(n, 2);
				const auto plane = [&](Port u, Port v) {
					return B::Out(fb.Node("combine2", BaseType::Vector2, { Arg("in1", u), Arg("in2", Op2("subtract", BaseType::Float, fb.Float(1.0), v)) }));
				};
				const auto atLeast = [&](Port a, Port b, Port then, Port otherwise) {
					return B::Out(fb.Node("ifgreatereq", BaseType::Vector2, { Arg("value1", a), Arg("value2", b), Arg("in1", then), Arg("in2", otherwise) }));
				};
				// |n.x| is the largest exactly when min(|n.x| - |n.y|, |n.x| - |n.z|) >= 0 (a float difference has the comparison's sign).
				const Port xMargin = B::Out(fb.Node("min", BaseType::Float,
					{ Arg("in1", Op2("subtract", BaseType::Float, ax, ay)), Arg("in2", Op2("subtract", BaseType::Float, ax, az)) }));
				return atLeast(xMargin, fb.Float(0.0), plane(py, pz), atLeast(ay, az, plane(pz, px), plane(px, py)));
			}

			// One parameter for every triplanar call: a parameter per call made one instance constant each, so the calls' coordinates
			// (position times density) could not be shared (stage 4f, P2).
			Port Density() {
				if (!m_density) {
					m_density = P("object_texel_density", BaseType::Float, Value::Float(1.0));
				}
				return *m_density;
			}

			// A tangent-space normal map by object triplanar: br_object_triplanar_normal decodes each plane's texel with the slot's
			// channels and Z reconstruction; negation and an inverted green are signs on the decoded normal, in that order, as the
			// fixed path decodes (DecodeMaterialNormalSample).
			Port TriplanarNormal() {
				const NormalSlot& n = m_a.normal;
				const auto channel = [&](size_t i) { return Value::Integer(n.texture.channels[i] > 3 ? static_cast<int32_t>(i) : n.texture.channels[i]); };
				const double s = n.negate ? -1.0 : 1.0;
				const uint32_t fn = LibraryFunction(fb, kObjectTriplanarNormalFunction);
				return B::Out(fb.Call(fn,
					{ Arg("file", File("normal_file")), Arg("density", Density()), Arg("channel_x", channel(0)), Arg("channel_y", channel(1)),
						Arg("channel_z", channel(2)), Arg("reconstruct_z", Value::Boolean(n.reconstructZ)),
						Arg("sign", Value::Vector3(s, n.invertGreen ? -s : s, s)) },
					"normal triplanar"));
			}

			// The displacement output (stage 4c): mix(displacement_min, displacement_max, saturate(h)) with h the height texel's
			// channels[0], at the height's transformed coordinate, or with heightUntransformed at its UV set as stored, clamped to
			// [0, 1] (the fixed path's object atlas read, reyesPatchCommon.hlsli).
			Port Displacement() {
				const TextureSlot& h = m_a.heightTexture;
				Port coordinate;
				if (m_a.heightUntransformed) {
					const Port uv = B::Out(fb.Node("texcoord", BaseType::Vector2, { Arg("index", Value::Integer(static_cast<int32_t>(h.uvSet))) }));
					coordinate = B::Out(fb.Node("clamp", BaseType::Vector2, { Arg("in", uv), Arg("low", 0.0), Arg("high", 1.0) }));
				} else {
					coordinate = Coordinate(h.uvSet, false);
				}
				const Port texel = ImageAt("height_file", h, coordinate, "height");
				const Port height = B::Out(fb.Node("clamp", BaseType::Float,
					{ Arg("in", Channel(texel, h.channels[0])), Arg("low", 0.0), Arg("high", 1.0) }));
				const Port range = B::Out(fb.Node("mix", BaseType::Float,
					{ Arg("bg", P("displacement_min", BaseType::Float, Value::Float(0.0))), Arg("fg", P("displacement_max", BaseType::Float, Value::Float(0.0))),
						Arg("mix", height) }));
				if (m_a.displacementScaleInput.empty()) {
					return range;
				}
				return Mul(BaseType::Float, range, B::Out(fb.External(m_a.displacementScaleInput, Plain(BaseType::Float), Value::Float(1.0))));
			}

			Port File(const std::string& fileParameter) {
				if (const auto it = m_files.find(fileParameter); it != m_files.end()) {
					return it->second;
				}
				const Port file = P(fileParameter, BaseType::Filename, Value::Filename(""), true);
				m_files.emplace(fileParameter, file);
				return file;
			}

			Port Geometric(const char* node, int32_t index) {
				std::vector<Arg> args{ Arg("space", Value::String("world")) };
				if (index >= 0) {
					args.emplace_back("index", Value::Integer(index));
				}
				return B::Out(fb.Node(node, BaseType::Vector3, args));
			}

			// br_parallax_uv at the height's transformed coordinate (stage 4b). The frame is the UV set's (the normal map's set when
			// there is one, as the fixed path builds its frame) carried through the affine map: d(x')/dP = a0 dx/dP + a1 dy/dP and
			// d(y')/dP = a3 dx/dP + a4 dy/dP, so it is the frame of the coordinate the march offsets.
			void Parallax() {
				const OpenPBRSurfaceArguments& a = m_a;
				const TextureSlot& h = a.heightTexture;
				const Port coordinate = Coordinate(h.uvSet, false);
				const int32_t frameSet = static_cast<int32_t>(a.normal.texture.Present() ? a.normal.texture.uvSet : h.uvSet);
				const Port t = Geometric("tangent", frameSet);
				const Port b = Geometric("bitangent", frameSet);
				const std::array<Port, 6>& m_affine = m_affines[0];
				const Port tangent = Add(BaseType::Vector3, Mul(BaseType::Vector3, t, m_affine[0]), Mul(BaseType::Vector3, b, m_affine[1]));
				const Port bitangent = Add(BaseType::Vector3, Mul(BaseType::Vector3, t, m_affine[3]), Mul(BaseType::Vector3, b, m_affine[4]));
				const Port normal = Geometric("normal", -1);
				const Port view = B::Out(fb.External(kViewDirectionWorld, { BaseType::Vector3, Space::World }, Value::Vector3(0.0, 0.0, 0.0)));
				Port scale = P("height_scale", BaseType::Float, Value::Float(0.05));
				if (!a.parallaxScaleInput.empty()) {
					scale = Mul(BaseType::Float, scale, B::Out(fb.External(a.parallaxScaleInput, Plain(BaseType::Float), Value::Float(1.0))));
				}
				Port steps = fb.Float(kParallaxMaxSteps);
				if (!a.parallaxStepsInput.empty()) {
					const Port x = B::Out(fb.External(a.parallaxStepsInput, Plain(BaseType::Float), Value::Float(1.0)));
					const Port cap = B::Out(fb.Node("ceil", BaseType::Float, { Arg("in", Mul(BaseType::Float, x, fb.Float(kParallaxMaxSteps))) }));
					steps = Op2("max", BaseType::Float, cap, fb.Float(kParallaxMinSteps));
				}
				const uint32_t def = fb.AddCustomDef(ParallaxUvDef());
				const NodeId march = fb.Custom(def,
					{ Arg("heightmap", File("height_file")), Arg("channel", Value::Integer(h.channels[0] > 3 ? 3 : h.channels[0])),
						Arg("texcoord", coordinate), Arg("scale", scale), Arg("steps", steps), Arg("tangent", tangent), Arg("bitangent", bitangent),
						Arg("normal", normal), Arg("view", view) },
					"parallax");
				m_parallax = B::Out(march, 0);
				m_parallaxSet = h.uvSet;
			}

			// The inner layer's texel (OP11.5a; OpenPBRSurfaceArguments::innerLayerTexture): read in the base's UV set at
			// uv * scale + depth * (d.t, d.b) / max(|d.n|, 0.05) - depth * refraction * (m.t, m.b), with the frame Parallax() uses
			// (the base's coordinate carried through the affine map), d the view and m the normal map's normal when there is one.
			Port InnerLayer(const TextureSlot& base, const std::optional<Port>& mapped) {
				const OpenPBRSurfaceArguments& a = m_a;
				const TextureSlot inner = S(a.innerLayerTexture, Canonical(ColorSpace::SrgbRec709, 0, 1, 2));
				const Port coordinate = Coordinate(base.uvSet, true, GroupOf(base));
				const int32_t frameSet = static_cast<int32_t>(a.normal.texture.Present() ? a.normal.texture.uvSet : base.uvSet);
				const Port t = Geometric("tangent", frameSet);
				const Port b = Geometric("bitangent", frameSet);
				const std::array<Port, 6>& m_affine = m_affines[0];
				const Port tangent = Add(BaseType::Vector3, Mul(BaseType::Vector3, t, m_affine[0]), Mul(BaseType::Vector3, b, m_affine[1]));
				const Port bitangent = Add(BaseType::Vector3, Mul(BaseType::Vector3, t, m_affine[3]), Mul(BaseType::Vector3, b, m_affine[4]));
				const Port n = Geometric("normal", -1);
				const Port view = B::Out(fb.External(kViewDirectionWorld, { BaseType::Vector3, Space::World }, Value::Vector3(0.0, 0.0, 0.0)));
				const auto dot = [&](Port x, Port y) { return B::Out(fb.Node("dotproduct", BaseType::Float, { Arg("in1", x), Arg("in2", y) })); };
				const Port depth = P("inner_layer_depth", BaseType::Float, Value::Float(0.0));
				const Port reach = Op2("divide", BaseType::Float, depth,
					Op2("max", BaseType::Float, B::Out(fb.Node("absval", BaseType::Float, { Arg("in", dot(view, n)) })), fb.Float(0.05)));
				Port du = Mul(BaseType::Float, dot(view, tangent), reach);
				Port dv = Mul(BaseType::Float, dot(view, bitangent), reach);
				if (mapped) {
					const Port tilt = Mul(BaseType::Float, depth, P("inner_layer_refraction", BaseType::Float, Value::Float(0.0)));
					du = Op2("subtract", BaseType::Float, du, Mul(BaseType::Float, dot(*mapped, tangent), tilt));
					dv = Op2("subtract", BaseType::Float, dv, Mul(BaseType::Float, dot(*mapped, bitangent), tilt));
				}
				const auto at = [&](Port v, int32_t i) { return B::Out(fb.Node("extract", BaseType::Float, { Arg("in", v), Arg("index", Value::Integer(i)) })); };
				const Port u = Add(BaseType::Float, Mul(BaseType::Float, at(coordinate, 0), P("inner_layer_scale_u", BaseType::Float, Value::Float(1.0))), du);
				const Port v = Add(BaseType::Float, Mul(BaseType::Float, at(coordinate, 1), P("inner_layer_scale_v", BaseType::Float, Value::Float(1.0))), dv);
				const Port c = B::Out(fb.Node("combine2", BaseType::Vector2, { Arg("in1", u), Arg("in2", v) }));
				return Rgb(ImageAt("inner_layer_file", inner, c, "inner layer"), inner);
			}

			// The normal map: decode the swizzled texel to MaterialX's [0, 1] encoding with the green inverted and z rebuilt as asked,
			// then normalmap with the scale (tangent space) or transformnormal (object space); negate flips the result.
			Port Normal() {
				const NormalSlot& n = m_a.normal;
				if (m_a.objectTriplanar && !n.objectSpace) {
					return TriplanarNormal();
				}
				// An object-space map reads its UV set under object triplanar too, as the fixed path does.
				const Port texel = m_a.objectTriplanar ? ImageAt("normal_file", n.texture, Coordinate(n.texture.uvSet, true, GroupOf(n.texture)), "normal")
													   : Image("normal_file", n.texture);
				m_normalTexel = texel;
				Port x = Channel(texel, n.texture.channels[0]);
				Port y = Channel(texel, n.texture.channels[1]);
				if (n.invertGreen) {
					y = Op2("subtract", BaseType::Float, fb.Float(1.0), y);
				}
				Port z;
				if (n.reconstructZ) {
					// z = sqrt(max(1 - dx^2 - dy^2, 0)) with d = 2 t - 1, encoded back as (z + 1) / 2.
					const auto decode = [&](Port t) { return Op2("subtract", BaseType::Float, Mul(BaseType::Float, t, fb.Float(2.0)), fb.Float(1.0)); };
					const Port dx = decode(x);
					const Port dy = decode(y);
					const Port r = Op2("subtract", BaseType::Float, Op2("subtract", BaseType::Float, fb.Float(1.0), Mul(BaseType::Float, dx, dx)), Mul(BaseType::Float, dy, dy));
					const Port dz = B::Out(fb.Node("sqrt", BaseType::Float, { Arg("in", Op2("max", BaseType::Float, r, fb.Float(0.0))) }));
					z = Mul(BaseType::Float, Add(BaseType::Float, dz, fb.Float(1.0)), fb.Float(0.5));
				} else {
					z = Channel(texel, n.texture.channels[2]);
				}
				const Port encoded = B::Out(fb.Node("combine3", BaseType::Vector3, { Arg("in1", x), Arg("in2", y), Arg("in3", z) }));
				Port normal;
				if (n.objectSpace) {
					const Port decoded = Op2("subtract", BaseType::Vector3, Mul(BaseType::Vector3, encoded, fb.Vec3(2.0, 2.0, 2.0)), fb.Vec3(1.0, 1.0, 1.0));
					const Port world = B::Out(fb.Node("transformnormal", BaseType::Vector3,
						{ Arg("in", decoded), Arg("fromspace", Value::String("object")), Arg("tospace", Value::String("world")) }));
					normal = B::Out(fb.Node("normalize", BaseType::Vector3, { Arg("in", world) }));
				} else {
					normal = B::Out(fb.Node("normalmap", BaseType::Vector3, { Arg("in", encoded), Arg("scale", P("normal_scale", BaseType::Float, Value::Float(1.0))) }));
				}
				if (n.negate) {
					normal = Mul(BaseType::Vector3, normal, fb.Vec3(-1.0, -1.0, -1.0));
				}
				return normal;
			}

			const OpenPBRSurfaceArguments& m_a;
			std::optional<Port> m_normalTexel;          // the normal map's texel, once Normal() read it from its UV set
			const GltfMaterialArguments* m_g = nullptr; // br_gltf_material (BuildGltf)
			std::vector<std::array<Port, 6>> m_affines;    // per transform group (one for br_openpbr_surface)
			std::vector<GltfTextureTransform> m_groups;    // br_gltf_material's (GltfTransformGroups)
			std::map<std::pair<uint32_t, uint32_t>, Port> m_coordinates; // by UV set and transform group
			std::map<std::string, Port> m_files;
			std::map<std::string, Port> m_procedurals; // procedural texels by "<procedural>/<output>"
			std::map<std::string, Port> m_proceduralParameters; // the procedural graphs' values by parameter name
			std::map<std::string, Port> m_triplanar; // object triplanar texels by file parameter
			std::optional<Port> m_density; // object_texel_density, shared by the triplanar calls
			std::optional<Port> m_glintCoordinate; // the glint lattice's coordinate (GlintCoordinate), when the base has a glint
			std::optional<Port> m_parallax; // the marched coordinate
			uint32_t m_parallaxSet = 0;
		};

		// --- br_parallax_uv's CPU twin: materialParallax.hlsli in float, operation for operation ---

		struct Float2 {
			float x = 0.0f, y = 0.0f;
		};
		struct Float3 {
			float x = 0.0f, y = 0.0f, z = 0.0f;
		};
		float Dot3(Float3 a, Float3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
		float Length2(Float2 a) { return std::sqrt(a.x * a.x + a.y * a.y); }
		Float2 F2(const Value& v) { return { static_cast<float>(v.f[0]), static_cast<float>(v.f[1]) }; }
		Float3 F3(const Value& v) { return { static_cast<float>(v.f[0]), static_cast<float>(v.f[1]), static_cast<float>(v.f[2]) }; }

		float RayLengthPixels(Float2 ray, Float2 ddx, Float2 ddy) {
			const float det = ddx.x * ddy.y - ddx.y * ddy.x;
			if (std::abs(det) < 1.0e-12f) {
				return Length2(ray) * (1.0f / std::sqrt(std::max(std::max(ddx.x * ddx.x + ddx.y * ddx.y, ddy.x * ddy.x + ddy.y * ddy.y), 1.0e-12f)));
			}
			return Length2({ ray.x * ddy.y - ray.y * ddy.x, ddx.x * ray.y - ddx.y * ray.x }) * (1.0f / std::abs(det));
		}

		float SecantBound(float boundA, float fA, float boundB, float fB) {
			const float denominator = fB - fA;
			const float root = std::abs(denominator) > 1.0e-5f ? (boundA * fB - boundB * fA) / denominator : 0.5f * (boundA + boundB);
			return std::clamp(root, std::min(boundA, boundB), std::max(boundA, boundB));
		}

		struct March {
			float bound = 0.0f, minStep = 0.0f, hitBound = 0.0f, hitF = 0.0f, missBound = 0.0f, missF = 0.0f;
			uint32_t refineSamplesLeft = 1;
			bool bracketed = false, finished = false;

			March(float top, float rayLengthPixels, uint32_t maxSteps) {
				// Clamped as a float, as the HLSL does (clamp of NaN is the low end there).
				const float wanted = std::ceil(rayLengthPixels * (1.0f / 0.5f));
				const float cap = static_cast<float>(std::max(maxSteps, 1u));
				const uint32_t stepCount = static_cast<uint32_t>(!(wanted >= 1.0f) ? 1.0f : std::min(wanted, cap));
				bound = top;
				minStep = top * (1.0f / static_cast<float>(stepCount));
				hitBound = missBound = top;
			}

			void Advance(float height) {
				const float f = bound - height;
				if (!bracketed && f > 0.0f) {
					missBound = bound;
					missF = f;
					if (bound <= 0.0f) {
						hitBound = 0.0f;
						hitF = 0.0f;
						finished = true;
						return;
					}
					bound = std::max(bound - std::max(minStep, 0.5f * f), 0.0f);
					return;
				}
				if (bracketed) {
					--refineSamplesLeft;
				} else if (missF <= 0.0f) {
					refineSamplesLeft = 0;
				}
				bracketed = true;
				if (f <= 0.0f) {
					hitBound = bound;
					hitF = f;
				} else {
					missBound = bound;
					missF = f;
				}
				finished = refineSamplesLeft == 0;
				bound = SecantBound(hitBound, hitF, missBound, missF);
			}
		};

		std::optional<std::vector<Value>> ParallaxUv(const CustomNodeCall& call) {
			if (call.inputs.size() != 9) {
				return std::nullopt;
			}
			const std::string& file = call.inputs[0].s;
			const int32_t channel = std::clamp(call.inputs[1].i, 0, 3);
			const Float2 texcoord = F2(call.inputs[2]);
			const float scale = static_cast<float>(call.inputs[3].f[0]);
			const float steps = static_cast<float>(call.inputs[4].f[0]);
			const Float3 tangent = F3(call.inputs[5]);
			const Float3 bitangent = F3(call.inputs[6]);
			const Float3 normal = F3(call.inputs[7]);
			const Float3 view = F3(call.inputs[8]);
			Float2 ddx, ddy;
			if (call.gradients.size() > 2) {
				ddx = F2(call.gradients[2][0]);
				ddy = F2(call.gradients[2][1]);
			}
			const auto result = [](Float2 uv) { return std::vector<Value>{ Value::Vector2(uv.x, uv.y) }; };

			const float maxHeight = std::max(scale, 0.0f);
			const float frameScale = std::max(Dot3(tangent, tangent), Dot3(bitangent, bitangent));
			if (!(maxHeight > 1.0e-5f) || !(frameScale > 1.0e-30f) || !(Dot3(view, view) > 0.0f)) {
				return result(texcoord);
			}
			const float invFrame = 1.0f / std::sqrt(frameScale);
			const Float3 toViewer{ -view.x, -view.y, -view.z };
			Float3 ts{ Dot3(tangent, toViewer) * invFrame, Dot3(bitangent, toViewer) * invFrame, Dot3(normal, toViewer) };
			const float invLength = 1.0f / std::sqrt(Dot3(ts, ts));
			ts = { ts.x * invLength, ts.y * invLength, ts.z * invLength };
			float denominator = ts.z * 0.7f + 0.3f;
			denominator = denominator >= 0.0f ? std::max(denominator, 0.15f) : std::min(denominator, -0.15f);
			const Float2 ray{ -(ts.x / denominator) * maxHeight, -(ts.y / denominator) * maxHeight };

			const float capF = std::max(steps, 1.0f);
			const uint32_t cap = capF >= 4294967040.0f ? 0xFFFFFFFFu : static_cast<uint32_t>(capF);
			March march(1.0f, RayLengthPixels(ray, ddx, ddy), cap);
			while (!march.finished) {
				const float u = texcoord.x + ray.x * (march.bound - 0.5f);
				const float v = texcoord.y + ray.y * (march.bound - 0.5f);
				TextureQuery q;
				q.file = file;
				q.colorSpace = ColorSpace::Data;
				q.uv = { u, 1.0f - v };
				q.node = std::string(call.node);
				const std::optional<std::array<double, 4>> texel = call.texels ? call.texels(q) : std::nullopt;
				march.Advance(texel ? static_cast<float>((*texel)[static_cast<size_t>(channel)]) : 1.0f);
			}
			const float t = SecantBound(march.hitBound, march.hitF, march.missBound, march.missF) - 0.5f;
			return result({ texcoord.x + ray.x * t, texcoord.y + ray.y * t });
		}

	} // namespace

	std::array<double, 6> MaterialXSpaceUvTransform(const UvTransform& t) {
		// MaterialX space is D3D space flipped in v: F(x, y) = (x, 1 - y). The transform in MaterialX space is F . T . F:
		// x' = m0 x - m1 y + m1 + o0, y' = -m2 x + m3 y + 1 - m3 - o1.
		const auto& m = t.m;
		return { m[0], -m[1], m[1] + t.offset[0], -m[2], m[3], 1.0 - m[3] - t.offset[1] };
	}

	MaterialGraph BuildOpenPBRSurface(const OpenPBRSurfaceArguments& a) {
		Body body(a);
		body.Build();
		std::vector<std::pair<std::string, Port>> outputs = std::move(body.outputs);
		const auto outputIndex = [&](const char* name) -> std::optional<uint32_t> {
			for (uint32_t i = 0; i < outputs.size(); ++i) {
				if (outputs[i].first == name) {
					return i;
				}
			}
			return std::nullopt;
		};
		const std::optional<uint32_t> occlusionOutput = outputIndex("occlusion");
		const std::optional<uint32_t> coverageOutput = outputIndex("coverage");
		const std::optional<uint32_t> displacementOutput = outputIndex("displacement");

		B b(a.name.empty() ? std::string("material") : a.name);
		const uint32_t fn = b.AddFunction(kOpenPBRSurfaceFunction, kOpenPBRSurfaceNode, std::move(body.fb), std::move(outputs));

		const std::array<double, 6> uv = MaterialXSpaceUvTransform(a.uvTransform);
		const double coatF0 = IorToF0(a.coatIor);
		std::vector<Arg> args{
			Arg("uv_affine_u", uv[0]), Arg("uv_affine_v", uv[1]), Arg("uv_affine_offset_u", uv[2]),
			Arg("uv_affine_x", uv[3]), Arg("uv_affine_y", uv[4]), Arg("uv_affine_offset_v", uv[5]),
			Arg("base_color", Color(a.baseColor)), Arg("base_color_file", Value::Filename(a.baseColorTexture.file)),
			Arg("metalness", a.metalness), Arg("metalness_file", Value::Filename(a.metalnessTexture.file)),
			Arg("roughness", a.roughness), Arg("roughness_file", Value::Filename(a.roughnessTexture.file)),
			Arg("specular_f0", Color(a.dielectricF0)), Arg("metal_f0_scale", a.metalF0Scale),
			Arg("emission", Color(a.emission)), Arg("emission_file", Value::Filename(a.emissionTexture.file)),
			Arg("diffuse_roughness", a.diffuseRoughness),
		};
		if (a.innerLayerTexture.Present() && a.baseColorTexture.Present() && !a.objectTriplanar) { // OP11.5a
			args.emplace_back("inner_layer_file", Value::Filename(a.innerLayerTexture.file));
			args.emplace_back("inner_layer_scale_u", a.innerLayerScale[0]);
			args.emplace_back("inner_layer_scale_v", a.innerLayerScale[1]);
			args.emplace_back("inner_layer_depth", a.innerLayerDepth);
			if (a.normal.texture.Present()) args.emplace_back("inner_layer_refraction", a.innerLayerRefraction);
		}
		if (a.specularWeightTexture.Present()) {
			args.emplace_back("specular_weight_file", Value::Filename(a.specularWeightTexture.file));
		}
		if (a.specularWeightFromNormalAlpha && a.normal.texture.Present() && !(a.objectTriplanar && !a.normal.objectSpace)) {
			args.emplace_back("specular_normal_alpha_amount", Value::Float(a.specularWeightNormalAlphaAmount));
		}
		if (a.normal.texture.Present()) {
			args.emplace_back("normal_file", Value::Filename(a.normal.texture.file));
			if (!a.normal.objectSpace && !a.objectTriplanar) { // the triplanar normal has no scale, as the fixed path
				args.emplace_back("normal_scale", a.normal.scale);
			}
		}
		if (a.glint) {
			args.emplace_back("glint_density", a.glintDensity);
			args.emplace_back("glint_micro_roughness", a.glintMicroRoughness);
			args.emplace_back("glint_filter_width", a.glintFilterWidth);
		}
		if (a.metalEdgeTint && F82Available()) {
			args.emplace_back("metal_edge_tint", Color(*a.metalEdgeTint));
		}
		// The optical inputs (D161): the parameters of the extensions Body::Build placed, by the same conditions.
		if (a.kindNode.empty()) {
			if (a.anisotropy && GltfAnisotropyAvailable()) {
				args.emplace_back("specular_roughness_anisotropy", std::clamp(a.specularRoughnessAnisotropy, 0.0, 1.0));
				args.emplace_back("anisotropy_cos", a.anisotropyRotationCosSin[0]);
				args.emplace_back("anisotropy_sin", a.anisotropyRotationCosSin[1]);
			}
			const bool thinSubsurface = a.subsurface && a.thinWalled && DiffuseTransmissionAvailable();
			const bool volumeSubsurface = a.subsurface && !a.thinWalled && SubsurfaceAvailable();
			if (thinSubsurface || volumeSubsurface) {
				args.emplace_back("subsurface_weight", std::clamp(a.subsurfaceWeight, 0.0, 1.0));
				args.emplace_back("subsurface_color", Value::Color3(std::clamp(a.subsurfaceColor[0], 0.0, 1.0), std::clamp(a.subsurfaceColor[1], 0.0, 1.0),
					std::clamp(a.subsurfaceColor[2], 0.0, 1.0)));
				args.emplace_back("subsurface_anisotropy", std::clamp(a.subsurfaceAnisotropy, -1.0, 1.0));
				if (volumeSubsurface) args.emplace_back("subsurface_radius", Color(a.subsurfaceRadius));
				if (a.subsurfaceColorTexture.Present()) { // thin-walled (OP11.4b) and volumetric (OP11.5a)
					args.emplace_back("subsurface_color_file", Value::Filename(a.subsurfaceColorTexture.file));
				}
			}
			if (a.transmission && SpecularTransmissionAvailable()) {
				args.emplace_back("transmission_weight", std::clamp(a.transmissionWeight, 0.0, 1.0));
				args.emplace_back("transmission_color", Color(a.transmissionColor));
				args.emplace_back("transmission_dispersion", (std::max)(a.transmissionDispersion, 0.0));
				if (!a.thinWalled && !volumeSubsurface && InteriorAvailable() && a.transmissionVolume) {
					args.emplace_back("transmission_absorption", Color(a.transmissionAbsorption));
					args.emplace_back("transmission_scattering", Color(a.transmissionScattering));
					args.emplace_back("transmission_anisotropy", std::clamp(a.transmissionAnisotropy, -1.0, 1.0));
				}
			}
			if (a.thinFilm && GltfIridescenceAvailable()) {
				args.emplace_back("thin_film_weight", std::clamp(a.thinFilmWeight, 0.0, 1.0));
				args.emplace_back("thin_film_thickness", (std::max)(a.thinFilmThicknessNm, 0.0));
				args.emplace_back("thin_film_ior", (std::max)(a.thinFilmIor, 1.0));
			}
		}
		if (a.coat) {
			args.emplace_back("coat_f0", coatF0);
			if (a.dielectricF0UnderCoat) {
				args.emplace_back("specular_f0_under_coat", Color(*a.dielectricF0UnderCoat));
			}
			args.emplace_back("coat_color", Color(a.coatColor));
			args.emplace_back("coat_color_file", Value::Filename(a.coatColorTexture.file));
			args.emplace_back("coat_roughness", a.coatRoughness);
			args.emplace_back("coat_roughness_file", Value::Filename(a.coatRoughnessTexture.file));
			args.emplace_back("coat_weight", a.coatWeight);
			args.emplace_back("coat_weight_file", Value::Filename(a.coatWeightTexture.file));
		}
		if (a.fuzz) {
			args.emplace_back("fuzz_color", Color(a.fuzzColor));
			args.emplace_back("fuzz_color_file", Value::Filename(a.fuzzColorTexture.file));
			args.emplace_back("fuzz_roughness", a.fuzzRoughness);
			args.emplace_back("fuzz_roughness_file", Value::Filename(a.fuzzRoughnessTexture.file));
			args.emplace_back("fuzz_weight", a.fuzzWeight);
			args.emplace_back("fuzz_weight_file", Value::Filename(a.fuzzWeightTexture.file));
		}
		if (a.alphaMode != AlphaMode::Opaque) {
			args.emplace_back("opacity", a.opacity);
			args.emplace_back("opacity_file", Value::Filename(a.opacityTexture.file));
		}
		if (a.occlusionTexture.Present()) {
			args.emplace_back("occlusion_file", Value::Filename(a.occlusionTexture.file));
			args.emplace_back("occlusion_strength", a.occlusionStrength);
		}
		if (a.heightTexture.Present() && (a.displacement || !a.objectTriplanar)) {
			args.emplace_back("height_file", Value::Filename(a.heightTexture.file));
			if (a.displacement) {
				args.emplace_back("displacement_min", a.displacementMin);
				args.emplace_back("displacement_max", a.displacementMax);
			} else {
				args.emplace_back("height_scale", a.heightScale);
			}
		}
		if (a.objectTriplanar) {
			args.emplace_back("object_texel_density", std::max(a.objectTexelDensity, 1.0e-6));
		}
		// The kind's record parameters (stage 4e), component k from kindParameters[k], in record order.
		std::deque<std::string> kindNames;
		if (!a.kindNode.empty()) {
			const KindSchema& schema = GetKindSchema(FindKindSchema(a.kindNode));
			const std::vector<double> record = KindRecordValues(schema, a.kindParameters);
			std::vector<const KindSchemaInput*> inputs;
			for (const KindSchemaInput& in : schema.inputs) {
				if (in.role == KindInputRole::Record) {
					inputs.push_back(&in);
				}
			}
			std::stable_sort(inputs.begin(), inputs.end(), [](const KindSchemaInput* x, const KindSchemaInput* y) { return x->recordIndex < y->recordIndex; });
			size_t k = 0;
			for (const KindSchemaInput* in : inputs) {
				Value v = in->defaultValue;
				const uint32_t count = std::max(FloatComponents(in->type.base), 1u);
				for (uint32_t c = 0; c < count; ++c, ++k) {
					if (FloatComponents(in->type.base) == 0) {
						v.i = static_cast<int32_t>(record[k]);
						v.b = record[k] != 0.0;
					} else {
						v.f[c] = record[k];
					}
				}
				args.emplace_back(kindNames.emplace_back("kind_" + in->name), std::move(v));
			}
		}

		const NodeId call = b.Call(fn, args, "surface");
		MaterialOutputs& o = b.Outputs();
		o.surface = B::Out(call, 0);
		if (occlusionOutput) {
			o.occlusion = B::Out(call, *occlusionOutput);
		}
		if (coverageOutput) {
			o.coverage = B::Out(call, *coverageOutput);
		}
		if (displacementOutput) {
			o.displacement = B::Out(call, *displacementOutput);
		}
		o.alphaMode = a.alphaMode;
		if (a.alphaMode != AlphaMode::Opaque) {
			o.alphaCutoff = a.alphaCutoffInput.empty() ? b.Float(a.alphaCutoff)
				: B::Out(b.External(a.alphaCutoffInput, { BaseType::Float, Space::None }, Value::Float(a.alphaCutoff)));
		}
		o.twoSided = a.twoSided;
		MaterialGraph graph = b.Build();
		graph.functions[fn].version = kOpenPBRSurfaceVersion; // the family matches it (FamilySpec::version)
		return graph;
	}

	std::vector<std::string> GltfTextureFiles(const GltfMaterialArguments& arguments) {
		GltfMaterialArguments g = arguments; // the visitors below take the arguments to edit
		std::vector<std::string> files;
		const auto add = [&](const std::string& file) {
			if (!file.empty() && std::find(files.begin(), files.end(), file) == files.end()) files.push_back(file);
		};
		for (const TextureSlot* slot : GltfTextureSlots(g)) {
			if (slot->procedural < 0) add(slot->file);
		}
		for (ProceduralGraph& graph : g.procedurals) {
			VisitProceduralFiles(graph, [&](ProceduralInput& in, ColorSpace) { add(in.text); });
		}
		return files;
	}

	std::vector<TextureSlot*> GltfTextureSlots(GltfMaterialArguments& g) {
		return { &g.baseColorTexture, &g.metallicTexture, &g.roughnessTexture, &g.normal.texture, &g.occlusionTexture, &g.emissiveTexture,
			&g.clearcoatTexture, &g.clearcoatRoughnessTexture, &g.sheenColorTexture, &g.sheenRoughnessTexture, &g.iridescenceTexture,
			&g.iridescenceThicknessTexture, &g.anisotropyTexture, &g.diffuseTransmissionTexture, &g.diffuseTransmissionColorTexture, &g.transmissionTexture };
	}

	bool GltfIridescenceAvailable() { return FindExtensionSchema(RegisteredExtensionNodeName(ThinFilmExtension().Name())) != kInvalid; }
	bool GltfAnisotropyAvailable() { return FindExtensionSchema(RegisteredExtensionNodeName(AnisotropyExtension().Name())) != kInvalid; }
	bool DiffuseTransmissionAvailable() { return FindExtensionSchema(RegisteredExtensionNodeName(DiffuseTransmissionExtension().Name())) != kInvalid; }
	bool SpecularTransmissionAvailable() { return FindExtensionSchema(RegisteredExtensionNodeName(SpecularTransmissionExtension().Name())) != kInvalid; }
	bool InteriorAvailable() { return FindExtensionSchema(RegisteredExtensionNodeName(InteriorExtension().Name())) != kInvalid; }
	bool F82Available() { return FindExtensionSchema(RegisteredExtensionNodeName(F82Extension().Name())) != kInvalid; }
	bool SubsurfaceAvailable() { return FindExtensionSchema(RegisteredExtensionNodeName(SubsurfaceExtension().Name())) != kInvalid; }

	UvTransform GltfUvTransform(const GltfTextureTransform& t) {
		const double c = std::cos(t.rotation);
		const double s = std::sin(t.rotation);
		UvTransform u;
		u.m = { c * t.scale[0], s * t.scale[1], -s * t.scale[0], c * t.scale[1] };
		u.offset = t.offset;
		return u;
	}

	std::string GltfKindSchemaNode(const GltfMaterialArguments& g) {
		if (g.kindName.empty() || g.unlit) {
			return {};
		}
		const ClosureKindModel* kind = FindClosureKind(g.kindName);
		if (kind == nullptr || !IsRegisteredKindId(static_cast<uint32_t>(kind->Id()))) {
			return {};
		}
		const KindSchemaId id = FindKindSchema(kind->Id());
		if (id == kInvalid) {
			return {};
		}
		const KindSchema& schema = GetKindSchema(id);
		const auto has = [&](KindInputRole role) {
			return std::any_of(schema.inputs.begin(), schema.inputs.end(), [&](const KindSchemaInput& in) { return in.role == role; });
		};
		for (const KindInputRole role : { KindInputRole::DiffuseAlbedo, KindInputRole::F0, KindInputRole::Roughness, KindInputRole::DiffuseRoughness,
				 KindInputRole::Emission, KindInputRole::Normal }) {
			if (!has(role)) {
				return {};
			}
		}
		if (g.glint && !has(KindInputRole::Glint)) {
			return {};
		}
		if (KindRecordComponents(schema) > kind->RecordWords() || kind->EncodeRecord(KindRecordValues(schema, g.kindParameters)) != kind->EncodeRecord(g.kindParameters)) {
			return {};
		}
		return schema.node;
	}

	namespace {
		// br_gltf_material's shape in br_openpbr_surface's form, procedural slots kept (the body reads them; GltfProxyArguments drops them).
		OpenPBRSurfaceArguments GltfShapeArguments(const GltfMaterialArguments& g);
	} // namespace

	OpenPBRSurfaceArguments GltfProxyArguments(const GltfMaterialArguments& g, const ProviderRegistry* providers) {
		OpenPBRSurfaceArguments a = GltfShapeArguments(g);
		// A procedural slot goes; the arguments it multiplied take the evaluated material's. A procedural normal map leaves the
		// geometric normal, a procedural occlusion none.
		std::optional<OpenPBRSurfaceArguments> evaluated;
		const auto drop = [&](TextureSlot& slot, const std::function<void(const OpenPBRSurfaceArguments&)>& take) {
			if (slot.procedural < 0) {
				return;
			}
			slot = {};
			if (!providers || !take) {
				return;
			}
			if (!evaluated) {
				evaluated = EvaluateProxyArguments(BuildGltfMaterial(g), *providers);
			}
			take(*evaluated);
		};
		drop(a.baseColorTexture, [&](const auto& e) { a.baseColor = e.baseColor; });
		drop(a.metalnessTexture, [&](const auto& e) { a.metalness = e.metalness; });
		drop(a.roughnessTexture, [&](const auto& e) { a.roughness = e.roughness; });
		drop(a.emissionTexture, [&](const auto& e) { a.emission = e.emission; });
		drop(a.coatWeightTexture, [&](const auto& e) { a.coatWeight = e.coatWeight; });
		drop(a.coatRoughnessTexture, [&](const auto& e) { a.coatRoughness = e.coatRoughness; });
		drop(a.fuzzColorTexture, [&](const auto& e) { a.fuzzColor = e.fuzzColor; a.fuzzWeight = e.fuzzWeight; });
		drop(a.fuzzRoughnessTexture, [&](const auto& e) { a.fuzzRoughness = e.fuzzRoughness; });
		drop(a.occlusionTexture, {});
		drop(a.normal.texture, {});
		return a;
	}

	OpenPBRSurfaceArguments EvaluateProxyArguments(const MaterialGraph& graph, const ProviderRegistry& providers) {
		OpenPBRSurfaceArguments a;
		a.name = graph.name;
		a.vertexColor = false; // the surface's colour holds what it reads of the stream
		a.alphaMode = graph.outputs.alphaMode;
		a.twoSided = graph.outputs.twoSided;
		const LinkResult link = Link(graph, providers);
		if (link.proxy) {
			return a;
		}
		ReferenceInputs inputs;
		inputs.texels = [](const TextureQuery& q) -> std::optional<std::array<double, 4>> {
			// No file: the white texel an unbound texture reads.
			return q.file.empty() ? std::array<double, 4>{ 1.0, 1.0, 1.0, 1.0 } : std::array<double, 4>{ 0.5, 0.5, 0.5, 1.0 };
		};
		// Off any simple tiling's grid lines: the mean over a pattern's cells, not one cell.
		constexpr std::array<std::array<double, 2>, 8> kPoints{ { { 0.066, 0.139 }, { 0.319, 0.083 }, { 0.571, 0.228 }, { 0.863, 0.172 }, { 0.117, 0.632 },
			{ 0.414, 0.871 }, { 0.687, 0.583 }, { 0.941, 0.764 } } };
		// Weighted sums over the points, each part over its own weight.
		struct Sum {
			double weight = 0.0, roughness = 0.0;
			Vec3 diffuse = Splat(0.0), f0 = Splat(0.0), emission = Splat(0.0), transmittance = Splat(0.0);
			void Add(const SlabParameters& p, double w) {
				weight += w;
				roughness += p.roughness * w;
				diffuse = diffuse + p.diffuseAlbedo * Splat(w);
				f0 = f0 + p.f0 * Splat(w);
				emission = emission + p.emission * Splat(w);
				transmittance = transmittance + p.mediumTransmittance * Splat(w);
			}
		};
		Sum base, coat, fuzz;
		double coverage = 0.0;
		size_t evaluated = 0;
		for (const auto& [u, v] : kPoints) {
			inputs.sample.values["uv0"] = Value::Vector2(u, v);
			MaterialReference reference(graph, link, inputs);
			const ReferenceMaterial m = reference.EvaluateMaterial();
			if (m.proxy || m.form.closures.empty()) {
				continue;
			}
			++evaluated;
			coverage += std::clamp(m.coverage, 0.0, 1.0);
			a.alphaCutoff = m.alphaCutoff;
			for (const ReferenceClosure& closure : m.closures) {
				if (closure.glint) {
					a.glint = true;
					a.glintDensity = closure.glintDensity;
					a.glintMicroRoughness = closure.glintMicroRoughness;
					a.glintFilterWidth = closure.glintFilterWidth;
				}
			}
			for (const NormalFormClosure& closure : m.form.closures) {
				const bool cover = closure.crossing >= 0.0;
				(closure.parameters.kind == ClosureKind::Fuzz ? fuzz : cover && closure.parameters.hasMedium ? coat : base).Add(closure.parameters, closure.weight);
			}
		}
		if (evaluated == 0) {
			return a;
		}
		const double points = static_cast<double>(evaluated);
		const auto rgb = [](const Vec3& c, double scale) { return std::array<double, 3>{ c.x * scale, c.y * scale, c.z * scale }; };
		if (a.alphaMode != AlphaMode::Opaque) {
			a.opacity = coverage / points;
		}
		if (base.weight > 0.0) {
			// The metallic workflow back from the mean diffuse albedo and F0: diffuse = c (1 - m), F0 = d (1 - m) + c m with the
			// dielectric d = 0.04; a low F0 is the dielectric's own.
			const std::array<double, 3> diffuse = rgb(base.diffuse, 1.0 / base.weight), f0 = rgb(base.f0, 1.0 / base.weight);
			const double f0Max = (std::max)({ f0[0], f0[1], f0[2] });
			if (f0Max <= 0.08) {
				a.baseColor = diffuse;
				a.dielectricF0 = f0;
			} else {
				const double diffuseMax = (std::max)({ diffuse[0], diffuse[1], diffuse[2] });
				const double dielectric = std::clamp(diffuseMax / (diffuseMax + f0Max), 0.0, 1.0);
				a.metalness = 1.0 - dielectric;
				for (size_t c = 0; c < 3; ++c) {
					a.baseColor[c] = std::clamp(diffuse[c] + f0[c] - 0.04 * dielectric, 0.0, 1.0);
				}
			}
			a.roughness = base.roughness / base.weight;
			a.emission = rgb(base.emission, 1.0 / points);
		}
		if (coat.weight > 0.0) {
			a.coat = true;
			a.coatWeight = std::clamp(coat.weight / points, 0.0, 1.0);
			a.coatColor = rgb(coat.transmittance, 1.0 / coat.weight);
			a.coatRoughness = coat.roughness / coat.weight;
			const double root = std::sqrt(std::clamp(coat.f0.x / coat.weight, 0.0, 0.9));
			a.coatIor = (1.0 + root) / (1.0 - root);
		}
		if (fuzz.weight > 0.0) {
			a.fuzz = true;
			a.fuzzWeight = std::clamp(fuzz.weight / points, 0.0, 1.0);
			a.fuzzColor = rgb(fuzz.diffuse, 1.0 / fuzz.weight);
			a.fuzzRoughness = fuzz.roughness / fuzz.weight;
		}
		return a;
	}

	namespace {
	OpenPBRSurfaceArguments GltfShapeArguments(const GltfMaterialArguments& g) {
		OpenPBRSurfaceArguments a;
		a.name = g.name;
		a.baseColor = { g.baseColorFactor[0], g.baseColorFactor[1], g.baseColorFactor[2] };
		a.baseColorTexture = g.baseColorTexture;
		a.vertexColor = g.vertexColor;
		a.metalness = g.metallicFactor;
		a.metalnessTexture = g.metallicTexture;
		a.roughness = g.roughnessFactor;
		a.roughnessTexture = g.roughnessTexture;
		const double f0 = IorToF0(g.ior);
		for (size_t c = 0; c < 3; ++c) {
			a.dielectricF0[c] = std::min(f0 * g.specularColorFactor[c], 1.0) * g.specularFactor;
			a.emission[c] = g.emissiveFactor[c] * g.emissiveStrength;
		}
		a.metalF0Scale = 1.0;
		a.emissionTexture = g.emissiveTexture;
		a.normal = g.normal;
		a.occlusionTexture = g.occlusionTexture;
		a.occlusionStrength = g.occlusionStrength;
		a.coat = g.clearcoat;
		a.coatWeight = g.clearcoatFactor;
		a.coatWeightTexture = g.clearcoatTexture;
		a.coatRoughness = g.clearcoatRoughnessFactor;
		a.coatRoughnessTexture = g.clearcoatRoughnessTexture;
		a.coatIor = 1.5;
		a.fuzz = g.sheen;
		// br_gltf_sheen's weight (OP9.5d): max(sheen colour), the colour over it (by the factor; a colour texture still tints).
		{
			const double c[3] = { std::clamp(g.sheenColorFactor[0], 0.0, 1.0), std::clamp(g.sheenColorFactor[1], 0.0, 1.0),
				std::clamp(g.sheenColorFactor[2], 0.0, 1.0) };
			const double weight = (std::max)({ c[0], c[1], c[2] });
			const double safe = (std::max)(weight, 0.00001);
			a.fuzzWeight = weight;
			a.fuzzColor = { c[0] / safe, c[1] / safe, c[2] / safe };
		}
		a.fuzzColorTexture = g.sheenColorTexture;
		a.fuzzRoughness = g.sheenRoughnessFactor;
		a.fuzzRoughnessTexture = g.sheenRoughnessTexture;
		a.glint = g.glint;
		a.glintDensity = g.glintDensity;
		a.glintMicroRoughness = g.glintMicroRoughness;
		a.glintFilterWidth = g.glintFilterWidth;
		a.kindNode = GltfKindSchemaNode(g);
		a.kindParameters = g.kindParameters;
		a.alphaMode = g.alphaMode;
		a.opacity = g.baseColorFactor[3];
		a.coverageFromBaseAlpha = g.alphaMode != AlphaMode::Opaque;
		a.alphaCutoff = g.alphaCutoff;
		a.twoSided = g.twoSided;
		// The proxy row carries one transform: the first present slot's (GltfTextureSlots order); the program reads one per slot.
		a.uvTransform = GltfUvTransform(GltfTransformGroups(g).front());
		if (g.unlit) {
			// The base colour is emission, lit by nothing: no diffuse, no specular, no normal map, no occlusion.
			a.emission = a.baseColor;
			a.emissionTexture = g.baseColorTexture;
			a.baseColor = { 0.0, 0.0, 0.0 };
			a.metalness = 0.0;
			a.metalnessTexture = {};
			a.roughness = 1.0;
			a.roughnessTexture = {};
			a.dielectricF0 = { 0.0, 0.0, 0.0 };
			a.normal = {};
			a.occlusionTexture = {};
			a.coat = a.fuzz = a.glint = false;
			a.kindNode.clear();
		}
		return a;
	}
	} // namespace

	MaterialGraph BuildGltfMaterial(const GltfMaterialArguments& g) {
		const OpenPBRSurfaceArguments shape = GltfShapeArguments(g);
		Body body(shape, &g);
		body.BuildGltf();
		std::vector<std::pair<std::string, Port>> outputs = std::move(body.outputs);
		const std::vector<std::pair<std::string, Value>> proceduralArguments = std::move(body.proceduralArguments);
		const auto outputIndex = [&](const char* name) -> std::optional<uint32_t> {
			for (uint32_t i = 0; i < outputs.size(); ++i) {
				if (outputs[i].first == name) {
					return i;
				}
			}
			return std::nullopt;
		};
		const std::optional<uint32_t> occlusionOutput = outputIndex("occlusion");
		const std::optional<uint32_t> coverageOutput = outputIndex("coverage");

		B b(g.name.empty() ? std::string("material") : g.name);
		const uint32_t fn = b.AddFunction(kGltfMaterialFunction, kGltfMaterialNode, std::move(body.fb), std::move(outputs));
		std::vector<Arg> args;
		const std::vector<GltfTextureTransform> groups = GltfTransformGroups(g);
		std::deque<std::string> affineNames;
		for (size_t k = 0; k < groups.size(); ++k) {
			const std::array<double, 6> uv = MaterialXSpaceUvTransform(GltfUvTransform(groups[k]));
			const char* suffixes[6] = { "u", "v", "offset_u", "x", "y", "offset_v" };
			for (size_t c = 0; c < 6; ++c) {
				args.emplace_back(affineNames.emplace_back(AffineName(k, suffixes[c])), uv[c]);
			}
		}
		args.emplace_back("base_color", Value::Color3(g.baseColorFactor[0], g.baseColorFactor[1], g.baseColorFactor[2]));
		// A slot bound to a procedural reads no file: the body declares no file parameter for it (ProceduralTexel).
		const auto file = [&](const char* parameter, const TextureSlot& slot) {
			if (slot.procedural < 0) {
				args.emplace_back(parameter, Value::Filename(slot.file));
			}
		};
		file("base_color_file", g.baseColorTexture);
		if (!g.unlit) {
			args.emplace_back("metallic", g.metallicFactor);
			file("metallic_file", g.metallicTexture);
			args.emplace_back("roughness", g.roughnessFactor);
			file("roughness_file", g.roughnessTexture);
			args.emplace_back("emissive", Color(g.emissiveFactor));
			file("emissive_file", g.emissiveTexture);
			args.emplace_back("emissive_strength", g.emissiveStrength);
			args.emplace_back("specular", g.specularFactor);
			args.emplace_back("specular_color", Color(g.specularColorFactor));
			args.emplace_back("ior", g.ior);
			if (g.normal.texture.Present()) {
				file("normal_file", g.normal.texture);
				if (!g.normal.objectSpace) {
					args.emplace_back("normal_scale", g.normal.scale);
				}
			}
			if (g.glint) {
				args.emplace_back("glint_density", g.glintDensity);
				args.emplace_back("glint_micro_roughness", g.glintMicroRoughness);
				args.emplace_back("glint_filter_width", g.glintFilterWidth);
			}
			if (g.clearcoat) {
				args.emplace_back("clearcoat", g.clearcoatFactor);
				file("clearcoat_file", g.clearcoatTexture);
				args.emplace_back("clearcoat_roughness", g.clearcoatRoughnessFactor);
				file("clearcoat_roughness_file", g.clearcoatRoughnessTexture);
			}
			if (g.iridescence && GltfIridescenceAvailable()) {
				args.emplace_back("iridescence", g.iridescenceFactor);
				if (g.iridescenceTexture.Present()) {
					file("iridescence_file", g.iridescenceTexture);
				}
				args.emplace_back("iridescence_thickness_max", g.iridescenceThicknessMaximum);
				if (g.iridescenceThicknessTexture.Present()) {
					args.emplace_back("iridescence_thickness_min", g.iridescenceThicknessMinimum);
					file("iridescence_thickness_file", g.iridescenceThicknessTexture);
				}
				args.emplace_back("iridescence_ior", g.iridescenceIor);
			}
			if (g.anisotropy && GltfAnisotropyAvailable()) {
				args.emplace_back("anisotropy_strength", g.anisotropyStrength);
				// The texture's direction is in its own space: its transform's rotation turns it back into the frame.
				const double rotation = g.anisotropyRotation - (g.anisotropyTexture.Present() && g.anisotropyTexture.procedural < 0 ? g.anisotropyTexture.transform.rotation : 0.0);
				args.emplace_back("anisotropy_cos", std::cos(rotation));
				args.emplace_back("anisotropy_sin", std::sin(rotation));
				if (g.anisotropyTexture.Present()) {
					file("anisotropy_file", g.anisotropyTexture);
				}
			}
			if (g.diffuseTransmission && DiffuseTransmissionAvailable()) {
				args.emplace_back("diffuse_transmission", g.diffuseTransmissionFactor);
				if (g.diffuseTransmissionTexture.Present()) {
					file("diffuse_transmission_file", g.diffuseTransmissionTexture);
				}
				args.emplace_back("diffuse_transmission_color", Color(g.diffuseTransmissionColorFactor));
				if (g.diffuseTransmissionColorTexture.Present()) {
					file("diffuse_transmission_color_file", g.diffuseTransmissionColorTexture);
				}
			}
			if (g.transmission && SpecularTransmissionAvailable()) {
				args.emplace_back("transmission", g.transmissionFactor);
				if (g.transmissionTexture.Present()) {
					file("transmission_file", g.transmissionTexture);
				}
				args.emplace_back("dispersion", g.dispersion);
				if (!g.thinWalled && InteriorAvailable()) {
					// KHR_materials_volume: attenuationColor at attenuationDistance, sigma_a = -ln(c) / d (0 at infinite distance).
					std::array<double, 3> absorption{ 0.0, 0.0, 0.0 };
					for (int k = 0; k < 3; ++k) {
						absorption[size_t(k)] = g.attenuationDistance > 0.0 ? -std::log(std::clamp(g.attenuationColor[size_t(k)], 1.0e-6, 1.0)) / g.attenuationDistance : 0.0;
					}
					args.emplace_back("volume_absorption", Color(absorption));
				}
			}
			if (g.subsurface && SubsurfaceAvailable()) {
				args.emplace_back("subsurface_weight", g.subsurfaceWeight);
				args.emplace_back("subsurface_color", Color(g.subsurfaceColor));
				args.emplace_back("subsurface_radius", Color(g.subsurfaceRadius));
				args.emplace_back("subsurface_anisotropy", g.subsurfaceAnisotropy);
			}
			if (g.sheen) {
				args.emplace_back("sheen_color", Color(g.sheenColorFactor));
				file("sheen_color_file", g.sheenColorTexture);
				args.emplace_back("sheen_roughness", g.sheenRoughnessFactor);
				file("sheen_roughness_file", g.sheenRoughnessTexture);
			}
			if (g.occlusionTexture.Present()) {
				file("occlusion_file", g.occlusionTexture);
				args.emplace_back("occlusion_strength", g.occlusionStrength);
			}
		}
		if (g.alphaMode != AlphaMode::Opaque) {
			args.emplace_back("alpha", g.baseColorFactor[3]);
		}
		std::deque<std::string> kindNames;
		if (!shape.kindNode.empty()) {
			const KindSchema& schema = GetKindSchema(FindKindSchema(shape.kindNode));
			const std::vector<double> record = KindRecordValues(schema, g.kindParameters);
			std::vector<const KindSchemaInput*> inputs;
			for (const KindSchemaInput& in : schema.inputs) {
				if (in.role == KindInputRole::Record) {
					inputs.push_back(&in);
				}
			}
			std::stable_sort(inputs.begin(), inputs.end(), [](const KindSchemaInput* x, const KindSchemaInput* y) { return x->recordIndex < y->recordIndex; });
			size_t k = 0;
			for (const KindSchemaInput* in : inputs) {
				Value v = in->defaultValue;
				const uint32_t count = std::max(FloatComponents(in->type.base), 1u);
				for (uint32_t c = 0; c < count; ++c, ++k) {
					if (FloatComponents(in->type.base) == 0) {
						v.i = static_cast<int32_t>(record[k]);
						v.b = record[k] != 0.0;
					} else {
						v.f[c] = record[k];
					}
				}
				args.emplace_back(kindNames.emplace_back("kind_" + in->name), std::move(v));
			}
		}

		for (const auto& [name, value] : proceduralArguments) {
			args.emplace_back(name, value);
		}

		const NodeId callNode = b.Call(fn, args, "surface");
		MaterialOutputs& o = b.Outputs();
		o.surface = B::Out(callNode, 0);
		if (occlusionOutput) {
			o.occlusion = B::Out(callNode, *occlusionOutput);
		}
		if (coverageOutput) {
			o.coverage = B::Out(callNode, *coverageOutput);
		}
		o.alphaMode = g.alphaMode;
		if (g.alphaMode != AlphaMode::Opaque) {
			o.alphaCutoff = b.Float(g.alphaCutoff);
		}
		o.twoSided = g.twoSided;
		MaterialGraph graph = b.Build();
		graph.functions[fn].version = kGltfMaterialVersion;
		return graph;
	}

	FamilySpec GltfMaterialFamily() {
		FamilySpec spec;
		spec.function = kGltfMaterialFunction;
		spec.version = kGltfMaterialVersion;
		for (const char* file : { "base_color_file", "metallic_file", "roughness_file", "emissive_file", "clearcoat_file", "clearcoat_roughness_file",
				 "sheen_color_file", "sheen_roughness_file" }) {
			const std::string_view name = file; // coverage reads (FamilyOptionalInput::coverage)
			spec.optional.push_back({ file, Value::Filename(""), { 1.0, 1.0, 1.0, 1.0 }, name == "base_color_file" || name == "opacity_file" });
		}
		return spec;
	}

	CustomNodeDef ParallaxUvDef() {
		CustomNodeDef d;
		d.name = kParallaxUvDefinition;
		d.node = kParallaxUvNode;
		d.version = 1;
		const auto input = [&](const char* name, BaseType type, Value value, bool uniform = false, Space space = Space::None) {
			d.inputs.push_back({ name, { type, space }, std::move(value), uniform });
		};
		input("heightmap", BaseType::Filename, Value::Filename(""), true);
		input("channel", BaseType::Integer, Value::Integer(0), true);
		input("texcoord", BaseType::Vector2, Value::Vector2(0.0, 0.0));
		input("scale", BaseType::Float, Value::Float(0.0));
		input("steps", BaseType::Float, Value::Float(kParallaxMaxSteps));
		input("tangent", BaseType::Vector3, Value::Vector3(0.0, 0.0, 0.0), false, Space::World);
		input("bitangent", BaseType::Vector3, Value::Vector3(0.0, 0.0, 0.0), false, Space::World);
		input("normal", BaseType::Vector3, Value::Vector3(0.0, 0.0, 1.0), false, Space::World);
		input("view", BaseType::Vector3, Value::Vector3(0.0, 0.0, 0.0), false, Space::World);
		FunctionOutput out;
		out.name = "texcoord_out";
		out.type = { BaseType::Vector2, Space::None };
		d.outputs.push_back(std::move(out));
		d.hlslFile = kParallaxUvHlslFile;
		d.hlslFunction = kParallaxUvHlslFunction;
		d.pure = true; // reads only its declared texture handle
		d.derivative = DerivativeRule::Passthrough;
		d.derivativeInput = "texcoord";
		d.requirements = { "view" };
		d.stages = kSliceSurface;
		return d;
	}

	CustomNodeTwin ParallaxUvTwin() { return ParallaxUv; }

	void AddLibraryCustomTwins(ReferenceInputs& inputs) { inputs.customTwins[kParallaxUvDefinition] = ParallaxUvTwin(); }

	FamilySpec OpenPBRSurfaceFamily() {
		FamilySpec spec;
		spec.function = kOpenPBRSurfaceFunction;
		spec.version = kOpenPBRSurfaceVersion;
		for (const char* file : { "base_color_file", "metalness_file", "roughness_file", "emission_file", "opacity_file", "coat_color_file", "coat_roughness_file",
				 "coat_weight_file", "fuzz_color_file", "fuzz_roughness_file", "fuzz_weight_file" }) {
			const std::string_view name = file; // coverage reads (FamilyOptionalInput::coverage)
			spec.optional.push_back({ file, Value::Filename(""), { 1.0, 1.0, 1.0, 1.0 }, name == "base_color_file" || name == "opacity_file" });
		}
		return spec;
	}

} // namespace slab::mg::library
