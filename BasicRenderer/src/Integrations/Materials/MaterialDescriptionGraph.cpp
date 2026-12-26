#include "Integrations/Materials/MaterialDescriptionGraph.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <vector>

#include "BasicRenderer/Assets/Material.h"
#include "BasicRenderer/Assets/MaterialDescription.h"
#include "BasicRenderer/Assets/Texture.h"
#include <ORGMaterials/Slab/SlabKinds.h>
#include "Integrations/Materials/Programs/BrMaterialPrograms.h"
#include "Integrations/Terrain/BrTerrain.h"
#include <ORGMaterials/Graph/MaterialNodeDefs.h>
#include <ORGMaterials/Graph/MaterialProcedurals.h>
#include <ORGMaterials/Graph/MaterialRow.h>
#if BASICRENDERER_HAS_MTLX
#include <ORGMaterials/MaterialsMtlx.h>
#include "Runtime/Settings/RendererSettingsHelpers.h"
#include "Runtime/Settings/SettingsManager.h"
#endif

namespace br::materials {

	namespace {
		// Switches read here: on for "1" or a truthy word (RendererSettingsHelpers.h).
		using br::runtime::renderer_settings::ReadTruthyEnvironmentFlag;

		namespace library = org::materials::graph::library;
		using org::materials::graph::ColorSpace;

		// Test switch (OP11.4b): BR_TEST_SKYRIM_4B_OFF=1 drops OP11.4b's inputs (the normal map's alpha as specular mask, the
		// environment mask and skyrim_envmap, Q8's transmission, the row's flag traits), so the library lowers as in OP11.4a: an A/B
		// on one build and one payload generation (read at run time; no cache stores it).
		bool SkyrimInputs4bOff() {
			static const bool off = ReadTruthyEnvironmentFlag("BR_TEST_SKYRIM_4B_OFF");
			return off;
		}

		// Test switch (OP11.5a): BR_TEST_SKYRIM_5A_OFF=1 lowers OP11.5a's types (multilayer parallax, snow, skin, hair, eye) as the
		// default and drops slots 6 and 7, so the library lowers as in OP11.4b (read at run time; no cache stores it).
		bool SkyrimInputs5aOff() {
			static const bool off = ReadTruthyEnvironmentFlag("BR_TEST_SKYRIM_5A_OFF");
			return off;
		}

		// Test switches (OP11.5b), read at run time (no cache stores them): BR_TEST_SKYRIM_5B_OFF=1 drops the Community Shaders PBR
		// record, so a PBR material lowers from the surface part's values as in OP11.5a; BR_TEST_SKYRIM_PBR_FULL=1 builds skyrim_pbr's
		// coat, fuzz and subsurface always (the structure A/B, SkyrimPbrStructure; D193). Every Skyrim graph is built after the
		// first call.
		bool SkyrimInputs5bOff() {
			static const bool off = [] {
				if (ReadTruthyEnvironmentFlag("BR_TEST_SKYRIM_PBR_FULL")) {
					org::materials::skyrim::SetSkyrimPbrStructure(org::materials::skyrim::SkyrimPbrStructure::Full);
				}
				return ReadTruthyEnvironmentFlag("BR_TEST_SKYRIM_5B_OFF") || SkyrimInputs5aOff() || SkyrimInputs4bOff();
			}();
			return off;
		}

		// Q8's setting (registered by RendererSettings from SARP_SKYRIM_SOFT_LIGHT_TRANSMISSION, off by default); a process without
		// settings (a preprocessor) reads the variable itself. Read as each material is made: a change applies to materials made
		// after it.
		bool SkyrimSoftLightTransmission() {
			try {
				return SettingsManager::GetInstance().getSettingGetter<bool>(kSkyrimSoftLightTransmissionSetting)();
			} catch (const std::exception&) {
				static const bool fromEnvironment = ReadTruthyEnvironmentFlag("SARP_SKYRIM_SOFT_LIGHT_TRANSMISSION");
				return fromEnvironment;
			}
		}

		double Clamp01(double x) { return std::clamp(x, 0.0, 1.0); }

		std::array<double, 3> Rgb(const DirectX::XMFLOAT3& c, double scale = 1.0) { return { c.x * scale, c.y * scale, c.z * scale }; }

		double IorToF0(double ior) {
			const double safe = (std::max)(ior, 1.0);
			const double f = (safe - 1.0) / (safe + 1.0);
			return f * f;
		}

		uint8_t ChannelIndex(uint32_t c, uint8_t fallback) { return c > 3u ? fallback : static_cast<uint8_t>(c); }

		class Converter {
		public:
			explicit Converter(const MaterialDescription& description) : m_desc(description) {}

			MaterialDescriptionGraph Run();
			// The description as the Skyrim library's argument block (SkyrimArgumentsFromDescription): the same slots and values Run
			// reads, before its arithmetic, which skyrim_default's body repeats (SkyrimSurfaceArguments).
			std::optional<org::materials::skyrim::SkyrimMaterialArguments> Skyrim();
			std::map<std::string, std::shared_ptr<TextureAsset>>& Textures() { return m_result.textures; }

		private:
			// The slot's file, colour space (the asset's, else the slot's default) and UV set; channels are set by the caller.
			library::TextureSlot Slot(const TextureAndConstant& slot, bool defaultSrgb) {
				library::TextureSlot s;
				if (!HasMaterialTextureBinding(slot)) {
					return s;
				}
				const TextureAsset* asset = slot.texture.get();
				if (asset && !asset->Meta().filePath.empty()) {
					s.file = asset->Meta().filePath;
				} else if (!slot.sourcePath.empty()) {
					s.file = slot.sourcePath;
				} else {
					char name[32];
					std::snprintf(name, sizeof(name), "asset:%p", static_cast<const void*>(asset));
					s.file = name;
				}
				const bool srgb = slot.sourceColorSpace != TextureSourceColorSpace::Default ? slot.sourceColorSpace == TextureSourceColorSpace::Srgb
					: asset ? asset->Meta().preferSRGB
							: defaultSrgb;
				s.colorSpace = srgb ? ColorSpace::SrgbRec709 : ColorSpace::Data;
				s.uvSet = slot.uvSetIndex;
				m_result.textures.emplace(s.file, slot.texture);
				return s;
			}

			// A colour slot: channels r, g, b from the slot's first three (missing ones default to r, g, b; past 3 reads 3); alpha is
			// its fourth, else the texel's alpha.
			library::TextureSlot ColorSlot(const TextureAndConstant& slot) {
				library::TextureSlot s = Slot(slot, true);
				for (size_t i = 0; i < 4; ++i) {
					s.channels[i] = i < slot.channels.size() ? ChannelIndex(slot.channels[i], 3) : static_cast<uint8_t>(i);
				}
				return s;
			}

			// A scalar slot: its first channel, else the fallback (the old lowering's rule).
			library::TextureSlot ScalarSlot(const TextureAndConstant& slot, uint8_t fallback) {
				library::TextureSlot s = Slot(slot, false);
				s.channels[0] = slot.channels.empty() ? fallback : ChannelIndex(slot.channels[0], 3);
				return s;
			}

			void Normal(library::OpenPBRSurfaceArguments& a) {
				const TextureAndConstant& slot = m_desc.normal;
				if (!HasMaterialTextureBinding(slot)) {
					return;
				}
				library::NormalSlot& n = a.normal;
				n.texture = Slot(slot, false);
				const std::vector<uint32_t>& ch = slot.channels;
				n.reconstructZ = ch.size() >= 3 && ch[2] == 4u;
				for (size_t i = 0; i < 3; ++i) {
					const uint32_t c = i < ch.size() ? ch[i] : static_cast<uint32_t>(i);
					n.texture.channels[i] = static_cast<uint8_t>(c > 3u ? i : c);
				}
				n.scale = slot.factor.Get();
				n.negate = m_desc.negateNormals;
				n.objectSpace = m_desc.brniflyModelSpaceNormals;
				// invertNormalGreen marks an OpenGL-convention map in the old evaluation, whose tangent frame has B along +v in
				// D3D texture space. MaterialX's frame has B along its own +v (-v in D3D), where an OpenGL map reads as stored: a
				// tangent-space map flips green when the description does not ask to. Object-space maps have no frame.
				n.invertGreen = n.objectSpace ? m_desc.invertNormalGreen : !m_desc.invertNormalGreen;
				// Under object triplanar (stage 4d) the flag is the fixed decode's sign on each plane's green, with no frame to convert.
				if (Triplanar() && !n.objectSpace) {
					n.invertGreen = m_desc.invertNormalGreen;
				}
			}

			bool Triplanar() const { return UsesObjectTriplanarStochastic(m_desc); }

			// The sampled or legacy emissive when present, else OpenPBR's colour times luminance (LowerEmission's rule).
			void Emission(library::OpenPBRSurfaceArguments& a, const OpenPBRMaterialParameters* openPBR) {
				const double factor = m_desc.emissive.factor.Get();
				const DirectX::XMFLOAT4& e = m_desc.emissiveColor;
				const bool textured = HasMaterialTextureBinding(m_desc.emissive);
				const bool legacyNonZero = textured || e.x > 0.0f || e.y > 0.0f || e.z > 0.0f;
				if (legacyNonZero && factor > 0.0) {
					a.emission = { e.x * factor, e.y * factor, e.z * factor };
					if (textured) {
						a.emissionTexture = ColorSlot(m_desc.emissive);
					}
				} else if (openPBR && openPBR->emissionLuminance > 0.0f) {
					a.emission = Rgb(openPBR->emissionColor, openPBR->emissionLuminance);
				} else {
					a.emission = { 0.0, 0.0, 0.0 };
				}
			}

			// A height map or height from base alpha: parallax (stage 4b), or Reyes displacement (stage 4c). The fixed path's rules
			// (Material.cpp compile flags; materialInputs.hlsli until stage 14d): base alpha wins over a height map; heights read channel 0 of the
			// map or channel 3 of the base colour; the scale is heightMapScale.
			bool HasHeight() const {
				return HasMaterialHeightBinding(m_desc) || (m_desc.heightMapFromBaseColorAlpha && HasMaterialTextureBinding(m_desc.baseColor));
			}

			// Reyes displacement (stage 4c): the function's displacement output, mix(geometricDisplacementMin, Max, saturate(h)) in
			// object units, h channel 0 of the height map (SupportsObjectReyesGeometricDisplacement admits no other channel and no
			// base alpha). The object atlas (AtlasBakedHeight) reads its own UV set as stored, clamped to [0, 1]; otherwise (the
			// BR_TEST_REYES_ANY_HEIGHT route) through the material's UV transform, as reyesPatchCommon.hlsli samples. The renderer's
			// scale is a host value the output is multiplied by (orgm.displacement_scale), the fade the host's
			// (CLodReyesDisplacementFade).
			void Displacement(library::OpenPBRSurfaceArguments& a) {
				a.heightTexture = Slot(m_desc.heightMap, false);
				a.heightTexture.channels[0] = 0;
				a.displacement = true;
				a.displacementMin = m_desc.geometricDisplacementMin;
				a.displacementMax = m_desc.geometricDisplacementMax;
				a.displacementScaleInput = kDisplacementScaleInput;
				a.heightUntransformed = m_desc.objectSurfaceSamplingMode == ObjectSurfaceSamplingMode::AtlasBakedHeight;
			}

			void Height(library::OpenPBRSurfaceArguments& a) {
				if (!HasHeight()) {
					return;
				}
				if (SupportsObjectReyesGeometricDisplacement(m_desc)) {
					Displacement(a);
					return;
				}
				if (Triplanar()) {
					return; // the fixed triplanar body has no parallax (stage 4d)
				}
				if (m_desc.heightMapFromBaseColorAlpha && HasMaterialTextureBinding(m_desc.baseColor)) {
					a.heightTexture = Slot(m_desc.baseColor, true);
					a.heightTexture.channels[0] = 3;
				} else {
					a.heightTexture = Slot(m_desc.heightMap, false);
					a.heightTexture.channels[0] = 0;
				}
				a.heightScale = m_desc.heightMapScale;
				a.parallaxScaleInput = kParallaxScaleInput;
				a.parallaxStepsInput = kParallaxFadeInput;
			}

			uint32_t Gaps() const {
				// Glints are not a gap since stage 4g: orgm_openpbr_surface lays the lattice where the fixed path does (glint_texcoord);
				// terrain since OP7.2 (BuildTerrainMaterialGraph).
				return 0u;
			}

			uint32_t Approximations() const {
				uint32_t approximations = 0;
				// A registered kind the library cannot state as the fixed path writes it (KindArguments) renders as its base, as an
				// unknown kind does.
				if (m_kindAsBase) {
					approximations |= DescriptionGraphApproximation::KindAsBase;
				}
				if (!m_desc.additionalTextures.empty()) {
					approximations |= DescriptionGraphApproximation::AdditionalTexturesIgnored;
				}
				// OpenPBR inputs recorded from USD that this path does not lower: every optical input over a registered kind's base (the
				// coat has its own closure) or whose extension no host registered (OpticalArguments lowers the rest, D161). Reported per
				// material, as glTF warns.
				if (m_desc.materialModel == MaterialModel::OpenPBR) {
					const auto& o = m_desc.openPBR;
					const bool kindBase = m_kindNodeBase; // a registered kind's closure as the base: no extensions over it
					const auto dropped = [&](bool present, bool available) { return present && (kindBase || !available); };
					if ((o.coatRoughnessAnisotropy > 0.0f && o.coatWeight > 0.0f && !library::GltfAnisotropyAvailable())
						|| dropped(o.subsurfaceWeight > 0.0f,
							o.geometryThinWalled ? library::DiffuseTransmissionAvailable() : library::SubsurfaceAvailable())
						|| dropped(o.transmissionWeight > 0.0f, library::SpecularTransmissionAvailable())
						|| dropped(o.thinFilmWeight > 0.0f, library::GltfIridescenceAvailable())
						|| dropped(o.specularRoughnessAnisotropy > 0.0f, library::GltfAnisotropyAvailable())) {
						approximations |= DescriptionGraphApproximation::OpticalInputsIgnored;
					}
				}
				return approximations;
			}

			// OpenPBR's optical inputs (D161, D131's lowering; W208's subsurface): the arguments BuildOpenPBRSurface lowers as the
			// open_pbr_surface mapping does (MaterialSurfaceShaders.cpp). Constants only: the description path has no textures for them.
			static void OpticalArguments(library::OpenPBRSurfaceArguments& a, const OpenPBRMaterialParameters& o) {
				a.thinWalled = o.geometryThinWalled;
				if (o.specularRoughnessAnisotropy > 0.0f) {
					a.anisotropy = true;
					a.specularRoughnessAnisotropy = Clamp01(o.specularRoughnessAnisotropy);
					a.anisotropyRotationCosSin = { o.specularAnisotropyRotationCosSin.x, o.specularAnisotropyRotationCosSin.y };
				}
				if (o.thinFilmWeight > 0.0f) {
					a.thinFilm = true;
					a.thinFilmWeight = Clamp01(o.thinFilmWeight);
					a.thinFilmThicknessNm = (std::max)(static_cast<double>(o.thinFilmThickness), 0.0) * 1000.0; // micrometres
					a.thinFilmIor = o.thinFilmIor;
				}
				if (o.subsurfaceWeight > 0.0f) {
					a.subsurface = true;
					a.subsurfaceWeight = Clamp01(o.subsurfaceWeight);
					a.subsurfaceColor = Rgb(o.subsurfaceColor);
					a.subsurfaceRadius = { o.subsurfaceRadiusScale.x * o.subsurfaceRadius, o.subsurfaceRadiusScale.y * o.subsurfaceRadius,
						o.subsurfaceRadiusScale.z * o.subsurfaceRadius };
					a.subsurfaceAnisotropy = o.subsurfaceScatterAnisotropy;
				}
				if (o.transmissionWeight > 0.0f) {
					a.transmission = true;
					a.transmissionWeight = Clamp01(o.transmissionWeight);
					const std::array<double, 3> color{ Clamp01(o.transmissionColor.x), Clamp01(o.transmissionColor.y), Clamp01(o.transmissionColor.z) };
					a.transmissionColor = color;
					if (o.transmissionDispersionScale > 0.0f) {
						a.transmissionDispersion = o.transmissionDispersionScale * 20.0 / (std::max)(static_cast<double>(o.transmissionDispersionAbbeNumber), 1.0e-3);
					}
					// Thick with a depth: a volume of colour C after depth d, sigma_t = -ln(C) / d, split by the scatter (W231) into
					// sigma_s = scatter sigma_t and sigma_a = sigma_t - sigma_s; the interface then untinted.
					const bool volumeSubsurface = a.subsurface && !a.thinWalled;
					if (!a.thinWalled && !volumeSubsurface) {
						a.transmissionThickness = (std::max)(static_cast<double>(o.transmissionThickness), 0.0);
					}
					if (!a.thinWalled && !volumeSubsurface && o.transmissionDepth > 0.0f) {
						a.transmissionVolume = true;
						a.transmissionColor = { 1.0, 1.0, 1.0 };
						const std::array<double, 3> scatter{ Clamp01(o.transmissionScatter.x), Clamp01(o.transmissionScatter.y), Clamp01(o.transmissionScatter.z) };
						for (int c = 0; c < 3; ++c) {
							const double sigmaT = -std::log((std::max)(color[c], 1.0e-4)) / (std::max)(static_cast<double>(o.transmissionDepth), 1.0e-6);
							a.transmissionScattering[c] = scatter[c] * sigmaT;
							a.transmissionAbsorption[c] = sigmaT - a.transmissionScattering[c];
						}
						a.transmissionAnisotropy = o.transmissionScatterAnisotropy;
					}
				}
			}

			// A registered closure kind (stage 4e): the base becomes the kind's closure through its schema, the description's
			// parameters its record. The fixed path builds closure 0 from the base's Slab values and EncodeRecord(parameters)
			// (the old lowering until stage 14e; materialSurfaceWrite.hlsli until stage 14d), so the kind renders as its base when the schema cannot say the same:
			// it lacks a Slab input the base sets, it has no glint inputs for a glint, or the record the schema's inputs make (the
			// parameters padded with the inputs' defaults, or cut to their count) encodes differently from the parameters themselves.
			void KindArguments(library::OpenPBRSurfaceArguments& a) {
				if (m_desc.extensionKind.name.empty()) {
					return;
				}
				const org::materials::slab::ClosureKindModel* kind = org::materials::slab::FindClosureKind(m_desc.extensionKind.name);
				if (kind == nullptr || !org::materials::slab::IsRegisteredKindId(static_cast<uint32_t>(kind->Id()))) {
					return;
				}
				m_kindAsBase = true;
				const org::materials::graph::KindSchemaId id = org::materials::graph::FindKindSchema(kind->Id());
				if (id == org::materials::graph::kInvalid) {
					return;
				}
				const org::materials::graph::KindSchema& schema = org::materials::graph::GetKindSchema(id);
				const auto has = [&](org::materials::graph::KindInputRole role) {
					return std::any_of(schema.inputs.begin(), schema.inputs.end(), [&](const org::materials::graph::KindSchemaInput& in) { return in.role == role; });
				};
				using Role = org::materials::graph::KindInputRole;
				for (const Role role : { Role::DiffuseAlbedo, Role::F0, Role::Roughness, Role::DiffuseRoughness, Role::Emission, Role::Normal }) {
					if (!has(role)) {
						return;
					}
				}
				if (m_desc.glintEnabled && !has(Role::Glint)) {
					return;
				}
				const std::vector<double> parameters(m_desc.extensionKind.parameters.begin(), m_desc.extensionKind.parameters.end());
				if (org::materials::graph::KindRecordComponents(schema) > kind->RecordWords() ||
					kind->EncodeRecord(org::materials::graph::KindRecordValues(schema, parameters)) != kind->EncodeRecord(parameters)) {
					return;
				}
				a.kindNode = schema.node;
				a.kindParameters = parameters;
				m_kindAsBase = false;
			}

			const MaterialDescription& m_desc;
			MaterialDescriptionGraph m_result;
			bool m_kindAsBase = false;
			bool m_kindNodeBase = false; // the base is a registered kind's closure (a.kindNode): the optical extensions are not applied
		};

		bool AnyBound(std::initializer_list<const TextureAndConstant*> slots) {
			for (const TextureAndConstant* slot : slots) {
				if (HasMaterialTextureBinding(*slot)) {
					return true;
				}
			}
			return false;
		}

		MaterialDescriptionGraph Converter::Run() {
			const bool isOpenPBR = m_desc.materialModel == MaterialModel::OpenPBR;
			const OpenPBRMaterialParameters canonical = BuildCanonicalOpenPBRMaterial(m_desc);
			const OpenPBRTextureBindings& pbrTextures = m_desc.openPBRTextures;
			library::OpenPBRSurfaceArguments a;
			a.name = m_desc.name.empty() ? std::string("material") : m_desc.name;

			// Base colour B, metalness m, roughness r and the two F0 sources, as the old lowering stated them.
			a.baseColorTexture = ColorSlot(m_desc.baseColor);
			a.metalnessTexture = ScalarSlot(m_desc.metallic, 0);
			a.roughnessTexture = ScalarSlot(m_desc.roughness, 0);
			if (isOpenPBR) {
				a.baseColor = Rgb(canonical.baseColor, canonical.baseWeight);
				a.metalness = Clamp01(canonical.baseMetalness);
				a.roughness = Clamp01(canonical.specularRoughness);
				// OpenPBR dielectric: specular_color * min(F0(ior) * specular_weight, 0.9999); a metal's F0 is
				// specular_weight * base_color, its edge tinted by specular_color through the F82 extension (OP10.2).
				const double weight = Clamp01(canonical.specularWeight);
				a.dielectricF0 = Rgb(canonical.specularColor, (std::min)(IorToF0(canonical.specularIor) * weight, 0.9999));
				a.metalF0Scale = weight;
				const bool tinted = canonical.specularColor.x != 1.0f || canonical.specularColor.y != 1.0f || canonical.specularColor.z != 1.0f;
				if (tinted && (canonical.baseMetalness > 0.0f || AnyBound({ &m_desc.metallic }))) {
					a.metalEdgeTint = Rgb(canonical.specularColor);
				}
				// Under the coat the dielectric's IOR is relative to the coat's (OP10.2, OpenPBR 1.1 §5).
				if (canonical.coatWeight > 0.0f || AnyBound({ &pbrTextures.coatWeight })) {
					const double relative = canonical.specularIor / (std::max)(double(canonical.coatIor), 1.0e-3);
					a.dielectricF0UnderCoat = Rgb(canonical.specularColor, (std::min)(IorToF0((std::max)(relative, 1.0 / (std::max)(relative, 1.0e-6))) * weight, 0.9999));
				}
				a.diffuseRoughness = Clamp01(canonical.baseDiffuseRoughness);
			} else {
				a.baseColor = Rgb(canonical.baseColor);
				a.metalness = canonical.baseMetalness;
				a.roughness = canonical.specularRoughness;
				a.dielectricF0 = Rgb(m_desc.resolvedSpecularF0);
				a.metalF0Scale = 1.0;
				a.diffuseRoughness = 0.0;
			}
			// Object triplanar (stage 4d): the slots the fixed body samples (base colour, opacity, metalness, roughness, occlusion,
			// emission, normal) read by orgm_object_triplanar; coat and fuzz textures stay unbound, as the fixed body samples none.
			const bool triplanar = Triplanar();
			a.objectTriplanar = triplanar;
			a.objectTexelDensity = (std::max)(static_cast<double>(m_desc.objectSurfaceTexelDensity), 1.0e-6);
			Emission(a, isOpenPBR ? &canonical : nullptr);
			Normal(a);
			Height(a);

			a.coat = (isOpenPBR && canonical.coatWeight > 0.0f) || AnyBound({ &pbrTextures.coatColor, &pbrTextures.coatWeight, &pbrTextures.coatRoughness });
			if (a.coat) {
				a.coatWeight = Clamp01(canonical.coatWeight);
				a.coatColor = Rgb(canonical.coatColor);
				a.coatRoughness = Clamp01(canonical.coatRoughness);
				if (!triplanar) {
					a.coatWeightTexture = ScalarSlot(pbrTextures.coatWeight, 0);
					a.coatColorTexture = ColorSlot(pbrTextures.coatColor);
					a.coatRoughnessTexture = ScalarSlot(pbrTextures.coatRoughness, 0);
				}
				a.coatIor = canonical.coatIor;
				if (isOpenPBR && canonical.coatRoughnessAnisotropy > 0.0f) {
					a.coatAnisotropy = true;
					a.coatRoughnessAnisotropy = Clamp01(canonical.coatRoughnessAnisotropy);
					a.coatAnisotropyRotationCosSin = { canonical.coatAnisotropyRotationCosSin.x, canonical.coatAnisotropyRotationCosSin.y };
				}
			}
			a.fuzz = (isOpenPBR && canonical.fuzzWeight > 0.0f) || AnyBound({ &pbrTextures.fuzzColor, &pbrTextures.fuzzWeight, &pbrTextures.fuzzRoughness });
			if (a.fuzz) {
				a.fuzzWeight = Clamp01(canonical.fuzzWeight);
				a.fuzzColor = Rgb(canonical.fuzzColor); // the library clamps colour times texel
				a.fuzzRoughness = Clamp01(canonical.fuzzRoughness);
				if (!triplanar) {
					a.fuzzWeightTexture = ScalarSlot(pbrTextures.fuzzWeight, 0);
					a.fuzzColorTexture = ColorSlot(pbrTextures.fuzzColor);
					a.fuzzRoughnessTexture = ScalarSlot(pbrTextures.fuzzRoughness, 0);
				}
			}

			a.glint = m_desc.glintEnabled;
			a.glintDensity = m_desc.glint.density;
			a.glintMicroRoughness = m_desc.glint.microRoughness;
			a.glintFilterWidth = m_desc.glint.filterWidth;
			KindArguments(a);
			m_kindNodeBase = !a.kindNode.empty();
			if (isOpenPBR) {
				OpticalArguments(a, canonical);
			}

			// Coverage: the transparency policy picks the mode; coverage is the geometry opacity times the base colour's alpha
			// times the opacity texture's channel (red unless the slot names one: an opacity map is compressed to that channel).
			const TransparencyPick transparency = PickTransparency(m_desc);
			if (transparency.isTransparent) {
				a.alphaMode = transparency.masked ? org::materials::graph::AlphaMode::Mask : org::materials::graph::AlphaMode::Blend;
				a.opacity = Clamp01(canonical.geometryOpacity);
				a.coverageFromBaseAlpha = true;
				a.opacityTexture = ScalarSlot(m_desc.opacity, 0);
			}
			a.alphaCutoff = Clamp01(m_desc.alphaCutoff);
			a.twoSided = PickDescriptionDoubleSided(m_desc);

			if (HasMaterialTextureBinding(m_desc.aoMap)) {
				a.occlusionTexture = ScalarSlot(m_desc.aoMap, 0);
				a.occlusionStrength = Clamp01(m_desc.aoMap.factor.Get());
			}

			// KHR_texture_transform: u' = c sx u + s sy v + o.x, v' = -s sx u + c sy v + o.y (BuildMaterialUvTransformGpu).
			const MaterialUvTransform& t = m_desc.uvTransform;
			const double c = std::cos(static_cast<double>(t.rotation));
			const double s = std::sin(static_cast<double>(t.rotation));
			a.uvTransform.m = { c * t.scale.x, s * t.scale.y, -s * t.scale.x, c * t.scale.y };
			a.uvTransform.offset = { t.offset.x, t.offset.y };

			m_result.gaps = Gaps();
			m_result.approximations = Approximations();
			m_result.graph = library::BuildOpenPBRSurface(a);
			m_result.arguments = std::move(a);
			return std::move(m_result);
		}

		std::array<double, 3> Rgb3(const DirectX::XMFLOAT3& c) { return { c.x, c.y, c.z }; }

		std::optional<org::materials::skyrim::SkyrimMaterialArguments> Converter::Skyrim() {
			namespace skyrim = org::materials::skyrim;
			if (m_desc.sourceFamily == MaterialSourceFamily::SarpTerrain || !m_desc.additionalTextures.empty()) {
				return std::nullopt;
			}
			if (!m_desc.extensionKind.name.empty()) {
				const org::materials::slab::ClosureKindModel* kind = org::materials::slab::FindClosureKind(m_desc.extensionKind.name);
				if (kind != nullptr && org::materials::slab::IsRegisteredKindId(static_cast<uint32_t>(kind->Id()))) {
					return std::nullopt; // a registered kind as the base: the block has no kind
				}
			}
			skyrim::SkyrimMaterialArguments args;
			args.name = m_desc.name;
			args.identity = { m_desc.sourceMaterialIdentity, m_desc.semanticFamily, m_desc.surfaceFlags, m_desc.diagnosticReason };

			skyrim::SurfaceInputs& s = args.surface;
			const OpenPBRMaterialParameters o = BuildCanonicalOpenPBRMaterial(m_desc);
			s.openPBR = m_desc.materialModel == MaterialModel::OpenPBR;
			skyrim::OpenPBRValues& v = s.values;
			v.baseWeight = o.baseWeight;
			v.baseColor = Rgb3(o.baseColor);
			v.baseDiffuseRoughness = o.baseDiffuseRoughness;
			v.baseMetalness = o.baseMetalness;
			v.subsurfaceWeight = o.subsurfaceWeight;
			v.subsurfaceColor = Rgb3(o.subsurfaceColor);
			v.subsurfaceRadius = o.subsurfaceRadius;
			v.subsurfaceRadiusScale = Rgb3(o.subsurfaceRadiusScale);
			v.subsurfaceScatterAnisotropy = o.subsurfaceScatterAnisotropy;
			v.specularWeight = o.specularWeight;
			v.specularColor = Rgb3(o.specularColor);
			v.specularRoughness = o.specularRoughness;
			v.specularRoughnessAnisotropy = o.specularRoughnessAnisotropy;
			v.specularIor = o.specularIor;
			v.specularAnisotropyRotationCosSin = { o.specularAnisotropyRotationCosSin.x, o.specularAnisotropyRotationCosSin.y };
			v.coatWeight = o.coatWeight;
			v.coatColor = Rgb3(o.coatColor);
			v.coatRoughness = o.coatRoughness;
			v.coatIor = o.coatIor;
			v.fuzzWeight = o.fuzzWeight;
			v.fuzzColor = Rgb3(o.fuzzColor);
			v.fuzzRoughness = o.fuzzRoughness;
			v.transmissionWeight = o.transmissionWeight;
			v.transmissionColor = Rgb3(o.transmissionColor);
			v.transmissionDepth = o.transmissionDepth;
			v.transmissionScatter = Rgb3(o.transmissionScatter);
			v.transmissionScatterAnisotropy = o.transmissionScatterAnisotropy;
			v.transmissionDispersionScale = o.transmissionDispersionScale;
			v.transmissionDispersionAbbeNumber = o.transmissionDispersionAbbeNumber;
			v.thinFilmWeight = o.thinFilmWeight;
			v.thinFilmThickness = o.thinFilmThickness;
			v.thinFilmIor = o.thinFilmIor;
			v.emissionLuminance = o.emissionLuminance;
			v.emissionColor = Rgb3(o.emissionColor);
			v.geometryOpacity = o.geometryOpacity;
			v.geometryThinWalled = o.geometryThinWalled;
			s.legacyF0 = Rgb3(m_desc.resolvedSpecularF0);

			const OpenPBRTextureBindings& pbrTextures = m_desc.openPBRTextures;
			s.base = ColorSlot(m_desc.baseColor);
			s.metalness = ScalarSlot(m_desc.metallic, 0);
			s.roughness = ScalarSlot(m_desc.roughness, 0);
			if (HasMaterialTextureBinding(m_desc.emissive)) {
				s.emission = ColorSlot(m_desc.emissive);
			}
			s.emissiveColor = { m_desc.emissiveColor.x, m_desc.emissiveColor.y, m_desc.emissiveColor.z };
			s.emissiveFactor = m_desc.emissive.factor.Get();
			if (HasMaterialTextureBinding(m_desc.normal)) {
				library::OpenPBRSurfaceArguments normal;
				Normal(normal);
				s.normal = normal.normal;
				s.normal.invertGreen = m_desc.invertNormalGreen; // the map's convention; the body converts it to the frame's
			}
			if (HasMaterialTextureBinding(m_desc.aoMap)) {
				s.occlusion = ScalarSlot(m_desc.aoMap, 0);
				s.occlusionStrength = m_desc.aoMap.factor.Get();
			}
			s.coatWeight = ScalarSlot(pbrTextures.coatWeight, 0);
			s.coatColor = ColorSlot(pbrTextures.coatColor);
			s.coatRoughness = ScalarSlot(pbrTextures.coatRoughness, 0);
			s.fuzzWeight = ScalarSlot(pbrTextures.fuzzWeight, 0);
			s.fuzzColor = ColorSlot(pbrTextures.fuzzColor);
			s.fuzzRoughness = ScalarSlot(pbrTextures.fuzzRoughness, 0);

			// Height: the map wins unless the diffuse's alpha is the height (the body takes the diffuse's read then).
			if (HasMaterialHeightBinding(m_desc)) {
				s.height = Slot(m_desc.heightMap, false);
			}
			s.heightFromBaseAlpha = m_desc.heightMapFromBaseColorAlpha;
			s.heightScale = m_desc.heightMapScale;
			s.displacement = SupportsObjectReyesGeometricDisplacement(m_desc);
			s.displacementMin = m_desc.geometricDisplacementMin;
			s.displacementMax = m_desc.geometricDisplacementMax;
			s.displacementAtlas = m_desc.objectSurfaceSamplingMode == ObjectSurfaceSamplingMode::AtlasBakedHeight;
			s.objectTriplanar = Triplanar();
			s.objectTexelDensity = m_desc.objectSurfaceTexelDensity;

			// The Skyrim slots the fixed ones do not hold (OP11.4b) and the host's policies over them; none under the test switch.
			if (!SkyrimInputs4bOff()) {
				s.environmentMask = ScalarSlot(m_desc.skyrimTextures.environmentMask, 0);
				s.softLight = ColorSlot(m_desc.skyrimTextures.softLight);
				if (!SkyrimInputs5aOff()) {
					s.innerLayer = ColorSlot(m_desc.skyrimTextures.innerLayer);
					s.backlight = ScalarSlot(m_desc.skyrimTextures.backlight, 0);
				}
				s.softLightTransmission = SkyrimSoftLightTransmission();
			} else {
				s.normalAlphaSpecularMask = false;
			}

			s.glint = m_desc.glintEnabled;
			s.glintDensity = m_desc.glint.density;
			s.glintMicroRoughness = m_desc.glint.microRoughness;
			s.glintFilterWidth = m_desc.glint.filterWidth;

			switch (m_desc.blendState) {
			case BlendState::BLEND_STATE_OPAQUE: s.alphaPolicy = skyrim::AlphaPolicy::Opaque; break;
			case BlendState::BLEND_STATE_MASK: s.alphaPolicy = skyrim::AlphaPolicy::Mask; break;
			case BlendState::BLEND_STATE_BLEND: s.alphaPolicy = skyrim::AlphaPolicy::Blend; break;
			default: s.alphaPolicy = skyrim::AlphaPolicy::Infer; break;
			}
			s.opacityFactor = m_desc.opacity.factor.Get();
			s.opacity = ScalarSlot(m_desc.opacity, 0);
			s.alphaCutoff = m_desc.alphaCutoff;
			s.forceTwoSided = m_desc.forceDoubleSided;
			s.uvOffset = { m_desc.uvTransform.offset.x, m_desc.uvTransform.offset.y };
			s.uvScale = { m_desc.uvTransform.scale.x, m_desc.uvTransform.scale.y };
			s.uvRotation = m_desc.uvTransform.rotation;
			if (m_desc.skyrimPbr && !SkyrimInputs5bOff()) {
				args.pbr = *m_desc.skyrimPbr; // OP11.5b: skyrim_pbr reads the raw record
			}
			return args;
		}

		constexpr std::pair<uint32_t, const char*> kGapNames[] = {
			{ 0u, "" },
		};

		constexpr std::pair<uint32_t, const char*> kApproximationNames[] = {
			{ DescriptionGraphApproximation::KindAsBase, "kind_as_base" },
			{ DescriptionGraphApproximation::AdditionalTexturesIgnored, "additional_textures_ignored" },
			{ DescriptionGraphApproximation::OpticalInputsIgnored, "optical_inputs_ignored" },
		};

		template <size_t N>
		std::string DescribeBits(uint32_t bits, const std::pair<uint32_t, const char*> (&names)[N]) {
			std::string text;
			for (const auto& [bit, name] : names) {
				if ((bits & bit) != 0) {
					text += text.empty() ? "" : " ";
					text += name;
				}
			}
			return text;
		}

	} // namespace

	namespace {

		// Sets a constant node's value: a new literal, as literals may be shared between nodes.
		void SetGraphConstant(org::materials::graph::MaterialGraph& graph, std::string_view name, const org::materials::graph::Value& value) {
			for (const org::materials::graph::Node& node : graph.body.nodes) {
				if (node.name != name || node.inputCount != 1) continue;
				org::materials::graph::Input& input = graph.body.inputs[node.firstInput];
				if (input.source != org::materials::graph::InputSource::Literal) break;
				input.literal = static_cast<uint32_t>(graph.literals.size());
				graph.literals.push_back(value);
				return;
			}
			throw std::runtime_error("the terrain material has no constant node " + std::string(name));
		}

	} // namespace

	org::materials::graph::MaterialGraph BuildTerrainMaterialGraph(const TerrainGraphArguments& terrain, TerrainMaterialForm form) {
		using org::materials::graph::Value;
		org::materials::graph::MaterialGraph graph = *br::render::BrTerrainMaterialGraph(form);
		SetGraphConstant(graph, "terrain_set", Value::Integer(static_cast<int32_t>(terrain.terrainSet)));
		SetGraphConstant(graph, "sample_flags", Value::Integer(static_cast<int32_t>(terrain.sampleFlags)));
		SetGraphConstant(graph, "displacement_min", Value::Float(terrain.displacementMin));
		SetGraphConstant(graph, "displacement_max", Value::Float(terrain.displacementMax));
		return graph;
	}

	org::materials::graph::MaterialGraph BuildTerrainMaterialGraph(const TerrainGraphArguments& terrain) {
		return BuildTerrainMaterialGraph(terrain, br::render::BrTerrainMaterialFormInUse());
	}

	MaterialDescriptionGraph BuildMaterialDescriptionGraph(const MaterialDescription& description, const TerrainGraphArguments& terrain) {
		if (description.sourceFamily == MaterialSourceFamily::SarpTerrain) {
			MaterialDescriptionGraph result;
			result.terrain = true;
			try {
				result.graph = BuildTerrainMaterialGraph(terrain);
			} catch (const std::exception& e) {
				// The row binds its proxy (an empty graph does not compile); the loader logged the document's diagnostics once.
				result.error = e.what();
			}
			return result;
		}
		return Converter(description).Run();
	}

	std::optional<org::materials::skyrim::SkyrimMaterialArguments> SkyrimArgumentsFromDescription(const MaterialDescription& description,
		std::map<std::string, std::shared_ptr<TextureAsset>>* textures) {
		// Test switch (OP11.2b): BR_TEST_SKYRIM_SOURCE_OFF=1 refuses every description, so Material::CreateSkyrimShared falls back to
		// the description path: an A/B of the Skyrim source on one build and one cache generation (this file is in no runtime
		// cache's fingerprint).
		static const bool skyrimSourceOff = ReadTruthyEnvironmentFlag("BR_TEST_SKYRIM_SOURCE_OFF");
		if (skyrimSourceOff) return std::nullopt;
		Converter converter(description);
		auto args = converter.Skyrim();
		if (args && textures) {
			// The files the graph reads (the block also holds reads the body drops, e.g. coat textures under object triplanar),
			// with the shader part the description carries: its reads depend on the type and flags (OP11.4b's masks and maps).
			textures->clear();
			const auto& all = converter.Textures();
			org::materials::skyrim::SkyrimMaterialArguments read = *args;
			if (description.skyrimShader) read.shader = SkyrimShaderForTest(*description.skyrimShader);
			for (const MaterialGraphImage& image : MaterialGraphImages(org::materials::skyrim::BuildSkyrimMaterial(read))) {
				if (const auto it = all.find(image.file); it != all.end()) textures->emplace(it->first, it->second);
			}
		}
		return args;
	}

	org::materials::skyrim::ShaderInputs SkyrimShaderForTest(const org::materials::skyrim::ShaderInputs& shader) {
		namespace skyrim = org::materials::skyrim;
		skyrim::ShaderInputs result = shader;
		if (SkyrimInputs4bOff() && result.type == skyrim::ShaderType::EnvironmentMap) result.type = skyrim::ShaderType::Default;
		if (SkyrimInputs5aOff() || SkyrimInputs4bOff()) {
			switch (result.type) {
			case skyrim::ShaderType::MultiLayerParallax:
			case skyrim::ShaderType::Snow:
			case skyrim::ShaderType::MultiIndexSnow:
			case skyrim::ShaderType::Face:
			case skyrim::ShaderType::SkinTint:
			case skyrim::ShaderType::HairTint:
			case skyrim::ShaderType::Eye: result.type = skyrim::ShaderType::Default; break; // OP11.5a's functions
			default: break;
			}
		}
		return result;
	}

	bool SkyrimRowFlagsApply() { return !SkyrimInputs4bOff(); }

	namespace {

		// What a network's or document's graph does not state or states as a program only: the mesh's sides, and the proxy's
		// arguments, the surface evaluated.
		void FinishSourceGraph(const MaterialGraphSource& source, MaterialDescriptionGraph& result) {
			result.graph.outputs.twoSided = result.graph.outputs.twoSided || source.twoSided;
			if (result.error.empty()) {
				result.arguments = library::EvaluateProxyArguments(result.graph, *br::render::ContentProgramProviders());
			}
			result.arguments.twoSided = result.graph.outputs.twoSided;
		}

		// A texture's name in the program, as a description's slot names it (MaterialDescriptionGraph.h): the asset's file, else
		// its address.
		std::string AssetFileName(const std::shared_ptr<TextureAsset>& asset) {
			if (!asset->Meta().filePath.empty()) return asset->Meta().filePath;
			char name[32];
			std::snprintf(name, sizeof(name), "asset:%p", static_cast<const void*>(asset.get()));
			return name;
		}

		// Adds an asset to a graph's textures and returns the name the graph reads it by: its file, or that with a number when another
		// asset of the same file has the name. A file has one asset per use (sampler, colour space, the channels its format keeps).
		std::string BindAsset(const std::shared_ptr<TextureAsset>& asset, MaterialDescriptionGraph& result) {
			const std::string file = AssetFileName(asset);
			std::string name = file;
			for (uint32_t use = 2; !result.textures.emplace(name, asset).second && result.textures.at(name) != asset; ++use) {
				name = file + "#" + std::to_string(use);
			}
			return name;
		}

		// The files a network's or procedural graph's nodes read, by the assets the importer loaded for them (any node with a file
		// input: image, tiledimage, triplanarprojection, ...). An sRGB asset's view decodes; the program decodes a colour space the
		// node states and the view does not (sRGB too, where the file is also read as data: LoadMaterialGraphSourceTextures).
		void BindProceduralFiles(const MaterialGraphSource& source, org::materials::graph::ProceduralGraph& graph, MaterialDescriptionGraph& result) {
			org::materials::graph::VisitProceduralFiles(graph, [&](org::materials::graph::ProceduralInput& in, ColorSpace space) {
				const auto found = source.textures.find(in.text);
				if (found == source.textures.end() || !found->second) return; // not loaded: the binding resolves to nothing
				in.text = BindAsset(found->second, result);
				if (found->second->Meta().preferSRGB) {
					in.colorspace = "srgb_texture";
				} else if (org::materials::graph::IsIdentityColorSpace(space)) {
					in.colorspace.clear();
				}
			});
		}

		// The displacement output of a network whose row takes object Reyes: the nodes the library's surface function builds for a
		// description's (MaterialLibrary.cpp Displacement): mix(min, max, saturate(h)) times the renderer's scale, h the red channel of
		// the row's height atlas at its UV set as stored, clamped to [0, 1].
		void AddNetworkDisplacement(const MaterialDescription& row, org::materials::graph::MaterialGraphBuilder& b, MaterialDescriptionGraph& result) {
			using org::materials::graph::Arg;
			using org::materials::graph::BaseType;
			using org::materials::graph::Port;
			using org::materials::graph::Value;
			using Builder = org::materials::graph::MaterialGraphBuilder;
			const TextureAndConstant& height = row.heightMap;
			const std::string file = height.texture ? AssetFileName(height.texture) : height.sourcePath;
			const bool srgb = height.sourceColorSpace != TextureSourceColorSpace::Default ? height.sourceColorSpace == TextureSourceColorSpace::Srgb
				: height.texture && height.texture->Meta().preferSRGB;
			result.textures.emplace(file, height.texture);
			const Port uv = Builder::Out(b.Node("texcoord", BaseType::Vector2, { Arg("index", Value::Integer(static_cast<int32_t>(height.uvSetIndex))) }));
			const Port coordinate = Builder::Out(b.Node("clamp", BaseType::Vector2, { Arg("in", uv), Arg("low", 0.0), Arg("high", 1.0) }));
			const std::vector<Arg> image{ Arg("file", Value::Filename(file)), Arg("texcoord", coordinate) };
			const Port texel = Builder::Out(b.NodeByDef(org::materials::graph::FindNodeDef("ND_image_color4"), image, "height",
				srgb ? ColorSpace::SrgbRec709 : ColorSpace::Data));
			const Port red = Builder::Out(b.Node("extract", BaseType::Float, { Arg("in", texel), Arg("index", Value::Integer(0)) }));
			const Port h = Builder::Out(b.Node("clamp", BaseType::Float, { Arg("in", red), Arg("low", 0.0), Arg("high", 1.0) }));
			const Port range = Builder::Out(b.Node("mix", BaseType::Float, { Arg("bg", Value::Float(row.geometricDisplacementMin)),
				Arg("fg", Value::Float(row.geometricDisplacementMax)), Arg("mix", h) }));
			const Port scale = Builder::Out(b.External(kDisplacementScaleInput, { BaseType::Float, org::materials::graph::Space::None }, Value::Float(1.0)));
			b.Outputs().displacement = Builder::Out(b.Node("multiply", BaseType::Float, { Arg("in1", range), Arg("in2", scale) }));
		}

		MaterialDescriptionGraph BuildNetworkSourceGraph(const MaterialGraphSource& source) {
			MaterialDescriptionGraph result;
			org::materials::graph::ProceduralGraph network = source.network;
			BindProceduralFiles(source, network, result);
			try {
				org::materials::graph::MaterialGraphBuilder builder(network.name);
				org::materials::graph::BuildSurfaceNetwork(builder, network, source.shaderNode);
				if (source.displacement && source.row && SupportsObjectReyesGeometricDisplacement(*source.row)) {
					AddNetworkDisplacement(*source.row, builder, result);
				}
				result.graph = builder.Build();
			} catch (const std::exception& e) {
				result.graph = {};
				result.error = e.what();
			}
			return result;
		}

#if BASICRENDERER_HAS_MTLX
		struct DocumentCache {
			std::mutex mutex;
			std::shared_ptr<const ::org::materials::mtlx::Libraries> libraries;
			std::string librariesError;
			std::map<std::string, std::shared_ptr<const ::org::materials::mtlx::LoadResult>> documents;
		};
		DocumentCache& Documents() {
			static DocumentCache cache;
			return cache;
		}
#endif

	} // namespace

	MaterialDocumentGraph LoadMaterialDocument(const std::string& document, const std::string& material) {
		MaterialDocumentGraph result;
#if BASICRENDERER_HAS_MTLX
		DocumentCache& cache = Documents();
		std::shared_ptr<const ::org::materials::mtlx::LoadResult> loaded;
		{
			std::scoped_lock lock(cache.mutex);
			if (!cache.libraries && cache.librariesError.empty()) {
				try {
					const br::render::BrTerrainMaterialSources sources = br::render::BrTerrainMaterialSourcesInUse();
					cache.libraries = ::org::materials::mtlx::Libraries::Load(sources.mtlxLibraries, sources.orgmlib, br::render::BrTerrainMaterialLibraries());
				} catch (const std::exception& e) {
					cache.librariesError = std::string("the MaterialX libraries do not load: ") + e.what();
				}
			}
			if (!cache.libraries) {
				result.error = cache.librariesError;
				return result;
			}
			auto& slot = cache.documents[document];
			if (!slot) {
				slot = std::make_shared<const ::org::materials::mtlx::LoadResult>(::org::materials::mtlx::LoadFile(*cache.libraries, document));
			}
			loaded = slot;
		}
		const ::org::materials::mtlx::LoadedMaterial* found = nullptr;
		if (material.empty()) {
			found = loaded->materials.empty() ? nullptr : &loaded->materials.front();
		} else {
			found = loaded->Find(material);
		}
		if (!found || found->proxy) {
			result.error = document + (material.empty() ? std::string(": no material") : ": material '" + material + "' does not load") + "\n" +
				org::materials::graph::FormatDiagnostics(loaded->diagnostics) + (found ? org::materials::graph::FormatDiagnostics(found->diagnostics) : std::string());
			return result;
		}
		result.graph = std::make_shared<const org::materials::graph::MaterialGraph>(found->graph);
#else
		(void)document;
		(void)material;
		result.error = "this build has no MaterialX (BASICRENDERER_WITH_MATERIALX): MaterialX documents do not load";
#endif
		return result;
	}

	std::vector<MaterialGraphImage> MaterialGraphImages(const org::materials::graph::MaterialGraph& graph) {
		// The graph's images (org::materials::graph::DeriveMaterialRowTraits, the row's streaming set), once per file and decode.
		std::vector<MaterialGraphImage> images;
		for (const org::materials::graph::MaterialRowImage& image : org::materials::graph::DeriveMaterialRowTraits(graph).images) {
			const bool srgb = image.colorSpace == org::materials::graph::ColorSpace::SrgbRec709;
			if (std::none_of(images.begin(), images.end(), [&](const MaterialGraphImage& m) { return m.file == image.file && m.srgb == srgb; })) {
				images.push_back({ image.file, srgb });
			}
		}
		return images;
	}

	std::vector<std::string> MaterialDocumentStreams(const std::string& document, const std::string& material) {
		const MaterialDocumentGraph loaded = LoadMaterialDocument(document, material);
		return loaded.graph ? org::materials::graph::DeriveMaterialRowTraits(*loaded.graph).streams : std::vector<std::string>{};
	}

	MaterialDescriptionGraph BuildMaterialGraphSourceGraph(const MaterialGraphSource& source) {
		namespace library = org::materials::graph::library;
		if (source.kind == MaterialGraphSourceKind::Network) {
			MaterialDescriptionGraph result = BuildNetworkSourceGraph(source);
			FinishSourceGraph(source, result);
			return result;
		}
		if (source.kind == MaterialGraphSourceKind::Document) {
			MaterialDescriptionGraph result;
			MaterialDocumentGraph loaded = LoadMaterialDocument(source.document, source.documentMaterial);
			if (!loaded.graph) {
				result.error = std::move(loaded.error);
				FinishSourceGraph(source, result);
				return result;
			}
			result.graph = *loaded.graph;
			// The loader names the images by their resolved files, the keys the importer loaded them under.
			for (const MaterialGraphImage& image : MaterialGraphImages(result.graph)) {
				if (const auto found = source.textures.find(image.file); found != source.textures.end() && found->second) {
					result.textures.emplace(image.file, found->second);
				}
			}
			FinishSourceGraph(source, result);
			return result;
		}
		if (source.kind == MaterialGraphSourceKind::Skyrim) {
			// The block's reads resolved to this run's assets (OP11.2b): each file to its asset's name (as the description's slot
			// names it, SkyrimArgumentsFromDescription), the diffuse's alpha variation from the asset. A read with no asset keeps its
			// file and binds nothing, as a description's source path does. The normal decode was set from the real format before
			// this (D38, MaterialManager::NormalizeContentNormalChannels); colour spaces are the block's (the asset's, or the slot's
			// stated one).
			MaterialDescriptionGraph result;
			(void)SkyrimInputs5bOff(); // the structure switch is set before any Skyrim graph is built
			org::materials::skyrim::SkyrimMaterialArguments a = source.skyrim;
			std::map<std::string, std::shared_ptr<TextureAsset>> files;
			const auto bind = [&](library::TextureSlot& slot) -> std::shared_ptr<TextureAsset> {
				if (!slot.Present()) return nullptr;
				const auto found = source.textures.find(slot.file);
				const std::shared_ptr<TextureAsset> asset = found != source.textures.end() ? found->second : nullptr;
				// The description's name for it: the asset's file, else the name the block already has (its source path or address).
				if (asset && !asset->Meta().filePath.empty()) slot.file = asset->Meta().filePath;
				files.emplace(slot.file, asset);
				return asset;
			};
			org::materials::skyrim::SurfaceInputs& s = a.surface;
			bind(s.base);
			for (library::TextureSlot* slot : { &s.metalness, &s.roughness, &s.emission, &s.normal.texture, &s.occlusion, &s.coatWeight,
					 &s.coatColor, &s.coatRoughness, &s.fuzzWeight, &s.fuzzColor, &s.fuzzRoughness, &s.height, &s.opacity, &s.environmentMask,
					 &s.softLight, &s.innerLayer, &s.backlight }) { // slots 6 and 7 (OP11.5a) bind too (D192)
				bind(*slot);
			}
			result.graph = org::materials::skyrim::BuildSkyrimMaterial(a);
			result.arguments = org::materials::skyrim::SkyrimSurfaceArguments(a);
			for (const MaterialGraphImage& image : MaterialGraphImages(result.graph)) {
				if (const auto found = files.find(image.file); found != files.end()) result.textures.emplace(found->first, found->second);
			}
			return result;
		}
		MaterialDescriptionGraph result;
		library::GltfMaterialArguments g = source.gltf;
		const auto bind = [&](library::TextureSlot& slot) {
			if (!slot.Present() || slot.procedural >= 0) {
				return; // absent, or a KHR_texture_procedurals output: no texture to bind (OP9.5c)
			}
			const auto found = source.textures.find(slot.file);
			const std::shared_ptr<TextureAsset> asset = found != source.textures.end() ? found->second : nullptr;
			if (!asset) {
				slot = {};
				return;
			}
			slot.file = BindAsset(asset, result);
			slot.colorSpace = asset->Meta().preferSRGB ? org::materials::graph::ColorSpace::SrgbRec709 : org::materials::graph::ColorSpace::Data;
		};
		for (library::TextureSlot* slot : library::GltfTextureSlots(g)) {
			bind(*slot);
		}
		for (org::materials::graph::ProceduralGraph& graph : g.procedurals) {
			BindProceduralFiles(source, graph, result);
		}
		result.graph = library::BuildGltfMaterial(g);
		result.arguments = library::GltfProxyArguments(g, br::render::ContentProgramProviders().get());
		return result;
	}

	std::string DescribeDescriptionGraphGaps(uint32_t gaps) {
		return DescribeBits(gaps, kGapNames);
	}

	std::string DescribeDescriptionGraphApproximations(uint32_t approximations) {
		return DescribeBits(approximations, kApproximationNames);
	}

} // namespace br::materials
