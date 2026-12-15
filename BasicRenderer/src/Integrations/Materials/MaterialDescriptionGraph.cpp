#include "Integrations/Materials/MaterialDescriptionGraph.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

#include "BasicRenderer/Assets/Material.h"
#include "BasicRenderer/Assets/MaterialDescription.h"
#include "BasicRenderer/Assets/Texture.h"
#include "SlabCore/SlabKinds.h"

namespace br::materials {

	namespace {

		namespace library = slab::mg::library;
		using slab::mg::ColorSpace;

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
				const bool srgb = asset ? asset->Meta().preferSRGB : defaultSrgb;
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
			// scale and fade are the host's (objectReyesDisplacementScale, CLodReyesDisplacementFade).
			void Displacement(library::OpenPBRSurfaceArguments& a) {
				a.heightTexture = Slot(m_desc.heightMap, false);
				a.heightTexture.channels[0] = 0;
				a.displacement = true;
				a.displacementMin = m_desc.geometricDisplacementMin;
				a.displacementMax = m_desc.geometricDisplacementMax;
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
				// Glints are not a gap since stage 4g: br_openpbr_surface lays the lattice where the fixed path does (glint_texcoord);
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
				return approximations;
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
				const slab::ClosureKindModel* kind = slab::FindClosureKind(m_desc.extensionKind.name);
				if (kind == nullptr || !slab::IsRegisteredKindId(static_cast<uint32_t>(kind->Id()))) {
					return;
				}
				m_kindAsBase = true;
				const slab::mg::KindSchemaId id = slab::mg::FindKindSchema(kind->Id());
				if (id == slab::mg::kInvalid) {
					return;
				}
				const slab::mg::KindSchema& schema = slab::mg::GetKindSchema(id);
				const auto has = [&](slab::mg::KindInputRole role) {
					return std::any_of(schema.inputs.begin(), schema.inputs.end(), [&](const slab::mg::KindSchemaInput& in) { return in.role == role; });
				};
				using Role = slab::mg::KindInputRole;
				for (const Role role : { Role::DiffuseAlbedo, Role::F0, Role::Roughness, Role::DiffuseRoughness, Role::Emission, Role::Normal }) {
					if (!has(role)) {
						return;
					}
				}
				if (m_desc.glintEnabled && !has(Role::Glint)) {
					return;
				}
				const std::vector<double> parameters(m_desc.extensionKind.parameters.begin(), m_desc.extensionKind.parameters.end());
				if (slab::mg::KindRecordComponents(schema) > kind->RecordWords() ||
					kind->EncodeRecord(slab::mg::KindRecordValues(schema, parameters)) != kind->EncodeRecord(parameters)) {
					return;
				}
				a.kindNode = schema.node;
				a.kindParameters = parameters;
				m_kindAsBase = false;
			}

			const MaterialDescription& m_desc;
			MaterialDescriptionGraph m_result;
			bool m_kindAsBase = false;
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
				// specular_weight * base_color (the F82 tint has no Schlick equivalent).
				const double weight = Clamp01(canonical.specularWeight);
				a.dielectricF0 = Rgb(canonical.specularColor, (std::min)(IorToF0(canonical.specularIor) * weight, 0.9999));
				a.metalF0Scale = weight;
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
			// emission, normal) read by br_object_triplanar; coat and fuzz textures stay unbound, as the fixed body samples none.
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

			// Coverage: the transparency policy picks the mode; coverage is the geometry opacity times the base colour's alpha
			// times the opacity texture's channel (alpha unless the slot names one).
			const TransparencyPick transparency = PickTransparency(m_desc);
			if (transparency.isTransparent) {
				a.alphaMode = transparency.masked ? slab::mg::AlphaMode::Mask : slab::mg::AlphaMode::Blend;
				a.opacity = Clamp01(canonical.geometryOpacity);
				a.coverageFromBaseAlpha = true;
				a.opacityTexture = ScalarSlot(m_desc.opacity, 3);
				if (triplanar && a.opacityTexture.Present()) {
					a.opacityTexture.channels[0] = 3; // the fixed triplanar body reads opacity's alpha
				}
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

		constexpr std::pair<uint32_t, const char*> kGapNames[] = {
			{ 0u, "" },
		};

		constexpr std::pair<uint32_t, const char*> kApproximationNames[] = {
			{ DescriptionGraphApproximation::KindAsBase, "kind_as_base" },
			{ DescriptionGraphApproximation::AdditionalTexturesIgnored, "additional_textures_ignored" },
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

	slab::mg::CustomNodeDef TerrainValueNodeDef(const char* name) {
		using namespace slab::mg;
		CustomNodeDef d;
		d.name = name;
		d.node = std::string(name).substr(3); // "terrain_..."
		d.inputs = {
			{ "position", { BaseType::Vector3, Space::None }, Value::Vector3(0.0, 0.0, 0.0), false, "Pworld" },
			{ "normal", { BaseType::Vector3, Space::None }, Value::Vector3(0.0, 1.0, 0.0), false, "Nworld" },
			{ "color", { BaseType::Color3, Space::None }, Value::Color3(1.0, 1.0, 1.0), false, {} },
			{ "terrain_set", { BaseType::Integer, Space::None }, Value::Integer(0), false, {} },
			{ "sample_flags", { BaseType::Integer, Space::None }, Value::Integer(0), false, {} },
		};
		d.outputs = { { "out", { BaseType::Float, Space::None }, {} } };
		// The function is a registered provider of the definition's name (no file of its own).
		d.derivative = DerivativeRule::Passthrough;
		d.derivativeInput = "position";
		return d;
	}

	slab::mg::CustomNodeDef TerrainSurfaceNodeDef() {
		using namespace slab::mg;
		CustomNodeDef d = TerrainValueNodeDef(kTerrainSurfaceNode);
		d.outputs = { { "out", { BaseType::Surface, Space::None }, {} } };
		d.surface = CustomSurfaceShape{ { DeclaredClosure{ slab::ClosureKind::Slab, true } } };
		return d;
	}

	slab::mg::MaterialGraph BuildTerrainMaterialGraph(const TerrainGraphArguments& terrain) {
		using namespace slab::mg;
		MaterialGraphBuilder b("sarp_terrain");
		const Port position = b.Geomprop("Pworld");
		const Port normal = b.Geomprop("Nworld");
		const Port color = MaterialGraphBuilder::Out(b.GeomProp("color0", BaseType::Color3, Value::Color3(1.0, 1.0, 1.0)));
		// One node per instance value, shared by the three nodes: each node reads the same instance slot, so the shared terrain
		// evaluation's key (terrain_material_nodes.hlsli) is provably equal between the surface and occlusion nodes and the
		// compiler keeps one evaluation (per-node literals gave each node its own slot and a second inlined evaluation).
		const Port terrainSet = b.Constant(Value::Integer(static_cast<int32_t>(terrain.terrainSet)), "terrain_set");
		const Port sampleFlags = b.Constant(Value::Integer(static_cast<int32_t>(terrain.sampleFlags)), "sample_flags");
		const auto call = [&](uint32_t def, const char* name) {
			return b.Custom(def, { Arg("position", position), Arg("normal", normal), Arg("color", color),
				Arg("terrain_set", terrainSet), Arg("sample_flags", sampleFlags) }, name);
		};
		const NodeId surface = call(b.AddCustomDef(TerrainSurfaceNodeDef()), "terrain_surface");
		const NodeId occlusion = call(b.AddCustomDef(TerrainValueNodeDef(kTerrainOcclusionNode)), "terrain_occlusion");
		const NodeId height = call(b.AddCustomDef(TerrainValueNodeDef(kTerrainHeightNode)), "terrain_height");
		MaterialOutputs& out = b.Outputs();
		out.surface = MaterialGraphBuilder::Out(surface);
		out.occlusion = MaterialGraphBuilder::Out(occlusion);
		out.blend.push_back({ "height", MaterialGraphBuilder::Out(height) });
		// The geometric displacement: the height, saturated, over the row's range. The slice reads the height node alone.
		const Port displacementMin = b.Constant(Value::Float(terrain.displacementMin), "displacement_min");
		const Port displacementMax = b.Constant(Value::Float(terrain.displacementMax), "displacement_max");
		const Port saturated = MaterialGraphBuilder::Out(b.Node("clamp", BaseType::Float,
			{ Arg("in", MaterialGraphBuilder::Out(height)), Arg("low", b.Float(0.0)), Arg("high", b.Float(1.0)) }));
		out.displacement = MaterialGraphBuilder::Out(b.Node("mix", BaseType::Float,
			{ Arg("bg", displacementMin), Arg("fg", displacementMax), Arg("mix", saturated) }));
		out.alphaMode = AlphaMode::Opaque;
		out.twoSided = false;
		return b.Build();
	}

	MaterialDescriptionGraph BuildMaterialDescriptionGraph(const MaterialDescription& description, const TerrainGraphArguments& terrain) {
		if (description.sourceFamily == MaterialSourceFamily::SarpTerrain) {
			MaterialDescriptionGraph result;
			result.graph = BuildTerrainMaterialGraph(terrain);
			result.terrain = true;
			return result;
		}
		return Converter(description).Run();
	}

	std::string DescribeDescriptionGraphGaps(uint32_t gaps) {
		return DescribeBits(gaps, kGapNames);
	}

	std::string DescribeDescriptionGraphApproximations(uint32_t approximations) {
		return DescribeBits(approximations, kApproximationNames);
	}

} // namespace br::materials
