#include "MaterialsSkyrim/SkyrimMaterial.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>
#include <tuple>
#include <type_traits>

namespace slab::mg::library::skyrim {

	namespace {

		constexpr std::array<const char*, static_cast<size_t>(ShaderType::Count)> kShaderTypeNames = {
			"DEFAULT", "ENVMAP", "GLOWMAP", "PARALLAX", "FACE", "SKINTINT", "HAIRTINT", "PARALLAXOCC", "MULTITEXTURELANDSCAPE",
			"LODLANDSCAPE", "SNOW", "MULTILAYERPARALLAX", "TREEANIM", "LODOBJECTS", "MULTIINDEXSNOW", "LODOBJECTSHD", "EYE", "CLOUD",
			"LODLANDSCAPENOISE", "MULTITEXTURELANDSCAPELODBLEND", "DISMEMBERMENT",
		};

		constexpr std::array<const char*, static_cast<size_t>(SkyrimFunction::Count)> kFunctionNames = {
			"skyrim_default", "skyrim_parallax", "skyrim_glow", "skyrim_pbr", "skyrim_envmap", "skyrim_multilayer_parallax",
			"skyrim_snow", "skyrim_skin", "skyrim_hair", "skyrim_eye", "skyrim_land",
		};

		double Clamp01(double x) { return std::clamp(x, 0.0, 1.0); }

		double IorToF0(double ior) {
			const double safe = (std::max)(ior, 1.0);
			const double f = (safe - 1.0) / (safe + 1.0);
			return f * f;
		}

		std::array<double, 3> Scaled(const std::array<double, 3>& c, double scale) { return { c[0] * scale, c[1] * scale, c[2] * scale }; }

		// --- serialization: every field in a fixed order, little-endian ---

		class Writer {
		public:
			explicit Writer(std::string& out) : m_out(out) {}
			void U8(uint8_t v) { m_out.push_back(static_cast<char>(v)); }
			void Bool(bool v) { U8(v ? 1u : 0u); }
			void U32(uint32_t v) {
				for (int i = 0; i < 4; ++i) U8(static_cast<uint8_t>(v >> (8 * i)));
			}
			void I32(int32_t v) { U32(static_cast<uint32_t>(v)); }
			void U64(uint64_t v) {
				for (int i = 0; i < 8; ++i) U8(static_cast<uint8_t>(v >> (8 * i)));
			}
			void F64(double v) { U64(std::bit_cast<uint64_t>(v)); }
			void Str(const std::string& s) {
				U32(static_cast<uint32_t>(s.size()));
				m_out.append(s);
			}
			template <size_t N> void F64s(const std::array<double, N>& a) {
				for (double v : a) F64(v);
			}
			void Slot(const TextureSlot& s) {
				Str(s.file);
				U8(static_cast<uint8_t>(s.colorSpace));
				for (uint8_t c : s.channels) U8(c);
				U32(s.uvSet);
				I32(s.procedural);
				Str(s.proceduralOutput);
				F64s(s.transform.offset);
				F64s(s.transform.scale);
				F64(s.transform.rotation);
			}

		private:
			std::string& m_out;
		};

		class Reader {
		public:
			explicit Reader(std::string_view in) : m_in(in) {}
			bool ok() const { return m_ok; }
			bool AtEnd() const { return m_pos == m_in.size(); }
			uint8_t U8() {
				if (m_pos >= m_in.size()) {
					m_ok = false;
					return 0;
				}
				return static_cast<uint8_t>(m_in[m_pos++]);
			}
			bool Bool() {
				const uint8_t v = U8();
				if (v > 1u) m_ok = false;
				return v != 0;
			}
			uint32_t U32() {
				uint32_t v = 0;
				for (int i = 0; i < 4; ++i) v |= static_cast<uint32_t>(U8()) << (8 * i);
				return v;
			}
			int32_t I32() { return static_cast<int32_t>(U32()); }
			uint64_t U64() {
				uint64_t v = 0;
				for (int i = 0; i < 8; ++i) v |= static_cast<uint64_t>(U8()) << (8 * i);
				return v;
			}
			double F64() { return std::bit_cast<double>(U64()); }
			std::string Str() {
				const uint32_t n = U32();
				if (!m_ok || n > m_in.size() - m_pos) {
					m_ok = false;
					return {};
				}
				std::string s(m_in.substr(m_pos, n));
				m_pos += n;
				return s;
			}
			template <size_t N> void F64s(std::array<double, N>& a) {
				for (double& v : a) v = F64();
			}
			template <typename E> E Enum(uint32_t count) {
				const uint32_t v = U32();
				if (v >= count) m_ok = false;
				return static_cast<E>(v);
			}
			void Slot(TextureSlot& s) {
				s.file = Str();
				s.colorSpace = static_cast<ColorSpace>(U8());
				for (uint8_t& c : s.channels) c = U8();
				s.uvSet = U32();
				s.procedural = I32();
				s.proceduralOutput = Str();
				F64s(s.transform.offset);
				F64s(s.transform.scale);
				s.transform.rotation = F64();
			}

		private:
			std::string_view m_in;
			size_t m_pos = 0;
			bool m_ok = true;
		};

		constexpr uint32_t kMagic = 0x4D52594Bu; // "KYRM" little-endian

		// One function per part, both directions through the same field list (`io` is a Writer or a Reader).
		template <typename IO, typename T> void Field(IO& io, T& v) {
			if constexpr (std::is_same_v<IO, Writer>) {
				if constexpr (std::is_same_v<T, bool>) io.Bool(v);
				else if constexpr (std::is_same_v<T, double>) io.F64(v);
				else if constexpr (std::is_same_v<T, uint32_t>) io.U32(v);
				else if constexpr (std::is_same_v<T, uint64_t>) io.U64(v);
				else if constexpr (std::is_same_v<T, std::string>) io.Str(v);
				else if constexpr (std::is_same_v<T, TextureSlot>) io.Slot(v);
				else io.F64s(v); // std::array<double, N>
			} else {
				if constexpr (std::is_same_v<T, bool>) v = io.Bool();
				else if constexpr (std::is_same_v<T, double>) v = io.F64();
				else if constexpr (std::is_same_v<T, uint32_t>) v = io.U32();
				else if constexpr (std::is_same_v<T, uint64_t>) v = io.U64();
				else if constexpr (std::is_same_v<T, std::string>) v = io.Str();
				else if constexpr (std::is_same_v<T, TextureSlot>) io.Slot(v);
				else io.F64s(v);
			}
		}

		template <typename IO, typename E> void EnumField(IO& io, E& v, uint32_t count) {
			if constexpr (std::is_same_v<IO, Writer>) io.U32(static_cast<uint32_t>(v));
			else v = io.template Enum<E>(count);
		}

		template <typename IO> void Shader(IO& io, ShaderInputs& s) {
			EnumField(io, s.property, 3u);
			EnumField(io, s.type, static_cast<uint32_t>(ShaderType::Count));
			Field(io, s.flags1);
			Field(io, s.flags2);
			Field(io, s.alphaProperty);
			Field(io, s.alphaFlags);
			Field(io, s.alphaThreshold);
			for (std::string& t : s.textures) Field(io, t);
			LightingAttributes& l = s.lighting;
			Field(io, l.uvOffset);
			Field(io, l.uvScale);
			Field(io, l.emissiveColor);
			Field(io, l.emissiveMultiple);
			Field(io, l.alpha);
			Field(io, l.glossiness);
			Field(io, l.specularColor);
			Field(io, l.specularStrength);
			Field(io, l.refractionStrength);
			Field(io, l.softLighting); // version 2
			Field(io, l.rimLightPower);
			Field(io, l.backLightPower);
			Field(io, l.subsurfaceRolloff);
			Field(io, l.environmentMapScale);
			Field(io, l.skinTintColor);
			Field(io, l.hairTintColor);
			Field(io, l.parallaxInnerLayerThickness);
			Field(io, l.parallaxRefractionScale);
			Field(io, l.parallaxInnerLayerTextureScale);
			Field(io, l.parallaxEnvmapStrength);
			Field(io, l.eyeCubemapScale);
		}

		template <typename IO> void Values(IO& io, OpenPBRValues& v) {
			Field(io, v.baseWeight);
			Field(io, v.baseColor);
			Field(io, v.baseDiffuseRoughness);
			Field(io, v.baseMetalness);
			Field(io, v.subsurfaceWeight);
			Field(io, v.subsurfaceColor);
			Field(io, v.subsurfaceRadius);
			Field(io, v.subsurfaceRadiusScale);
			Field(io, v.subsurfaceScatterAnisotropy);
			Field(io, v.specularWeight);
			Field(io, v.specularColor);
			Field(io, v.specularRoughness);
			Field(io, v.specularRoughnessAnisotropy);
			Field(io, v.specularIor);
			Field(io, v.specularAnisotropyRotationCosSin);
			Field(io, v.coatWeight);
			Field(io, v.coatColor);
			Field(io, v.coatRoughness);
			Field(io, v.coatIor);
			Field(io, v.fuzzWeight);
			Field(io, v.fuzzColor);
			Field(io, v.fuzzRoughness);
			Field(io, v.transmissionWeight);
			Field(io, v.transmissionColor);
			Field(io, v.transmissionDepth);
			Field(io, v.transmissionScatter);
			Field(io, v.transmissionScatterAnisotropy);
			Field(io, v.transmissionDispersionScale);
			Field(io, v.transmissionDispersionAbbeNumber);
			Field(io, v.thinFilmWeight);
			Field(io, v.thinFilmThickness);
			Field(io, v.thinFilmIor);
			Field(io, v.emissionLuminance);
			Field(io, v.emissionColor);
			Field(io, v.geometryOpacity);
			Field(io, v.geometryThinWalled);
		}

		template <typename IO> void Surface(IO& io, SurfaceInputs& s) {
			Field(io, s.openPBR);
			Values(io, s.values);
			Field(io, s.legacyF0);
			Field(io, s.base);
			Field(io, s.metalness);
			Field(io, s.roughness);
			Field(io, s.emission);
			Field(io, s.emissiveColor);
			Field(io, s.emissiveFactor);
			Field(io, s.normal.texture);
			Field(io, s.normal.objectSpace);
			Field(io, s.normal.reconstructZ);
			Field(io, s.normal.invertGreen);
			Field(io, s.normal.negate);
			Field(io, s.normal.scale);
			Field(io, s.occlusion);
			Field(io, s.occlusionStrength);
			for (TextureSlot* t : { &s.coatWeight, &s.coatColor, &s.coatRoughness, &s.fuzzWeight, &s.fuzzColor, &s.fuzzRoughness }) Field(io, *t);
			Field(io, s.height);
			Field(io, s.heightFromBaseAlpha);
			Field(io, s.heightScale);
			Field(io, s.displacement);
			Field(io, s.displacementMin);
			Field(io, s.displacementMax);
			Field(io, s.displacementAtlas);
			Field(io, s.objectTriplanar);
			Field(io, s.objectTexelDensity);
			Field(io, s.environmentMask);         // version 3
			Field(io, s.softLight);               // version 3
			Field(io, s.softLightTransmission);   // version 3
			Field(io, s.normalAlphaSpecularMask); // version 3
			Field(io, s.innerLayer);              // version 4
			Field(io, s.backlight);               // version 4
			Field(io, s.glint);
			Field(io, s.glintDensity);
			Field(io, s.glintMicroRoughness);
			Field(io, s.glintFilterWidth);
			EnumField(io, s.alphaPolicy, 4u);
			Field(io, s.opacityFactor);
			Field(io, s.opacity);
			Field(io, s.alphaCutoff);
			Field(io, s.forceTwoSided);
			Field(io, s.baseAlphaVaries);
			Field(io, s.uvOffset);
			Field(io, s.uvScale);
			Field(io, s.uvRotation);
		}

		template <typename IO> void Glint(IO& io, CommunityShadersGlint& g) {
			Field(io, g.enabled);
			Field(io, g.screenSpaceScale);
			Field(io, g.logMicrofacetDensity);
			Field(io, g.microfacetRoughness);
			Field(io, g.densityRandomization);
		}

		template <typename IO> void Pbr(IO& io, CommunityShadersPbrInputs& p) {
			EnumField(io, p.record, 3u);
			Field(io, p.roughnessScale);
			Field(io, p.displacementScale);
			Field(io, p.specularLevel);
			Field(io, p.subsurfaceColor);
			Field(io, p.subsurfaceOpacity);
			Field(io, p.coatColor);
			Field(io, p.coatStrength);
			Field(io, p.coatRoughness);
			Field(io, p.coatSpecularLevel);
			Field(io, p.innerLayerDisplacementOffset);
			Field(io, p.fuzzColor);
			Field(io, p.fuzzWeight);
			Field(io, p.emissive);
			Field(io, p.parallax);
			Field(io, p.subsurface);
			Field(io, p.subsurfaceFoliage);
			Glint(io, p.glint);
			Field(io, p.materialObject);
			Field(io, p.baseColorScale);
			Field(io, p.materialRoughness);
			Field(io, p.materialSpecularLevel);
			Glint(io, p.materialGlint);
		}

		template <typename IO> void All(IO& io, SkyrimMaterialArguments& a) {
			Field(io, a.name);
			Shader(io, a.shader);
			Surface(io, a.surface);
			Field(io, a.identity.sourceMaterialIdentity);
			Field(io, a.identity.semanticFamily);
			Field(io, a.identity.surfaceFlags);
			Field(io, a.identity.diagnosticReason);
			Pbr(io, a.pbr); // version 5
		}

		std::string Bytes(const SkyrimMaterialArguments& a) {
			std::string out;
			WriteSkyrimMaterialArguments(a, out);
			return out;
		}

		std::string Bytes(const SurfaceInputs& s) {
			std::string out;
			Writer w(out);
			Surface(w, const_cast<SurfaceInputs&>(s)); // Writer reads only
			return out;
		}

		std::array<double, 3> Tinted(const std::array<double, 3>& base, const std::array<double, 3>& tint) {
			return { base[0] * (std::max)(tint[0], 0.0), base[1] * (std::max)(tint[1], 0.0), base[2] * (std::max)(tint[2], 0.0) };
		}

		// The OP11.5a functions over skyrim_base's arguments (SkyrimSurfaceArguments' comment in the header; provisional values).
		void ApplyFunction(SkyrimFunction built, const SkyrimMaterialArguments& arguments, bool specular, OpenPBRSurfaceArguments& a) {
			const SurfaceInputs& s = arguments.surface;
			const LightingAttributes& l = arguments.shader.lighting;
			switch (built) {
			case SkyrimFunction::MultiLayerParallax:
				// The inner layer under the diffuse where its alpha is below 1, read at the layer's depth and refracted by the
				// cover's tilt; the cover a dielectric coat (the engine's environment reflection is the renderer's: W281).
				if (s.innerLayer.Present()) {
					a.innerLayerTexture = s.innerLayer;
					a.innerLayerScale = l.parallaxInnerLayerTextureScale;
					a.innerLayerDepth = (std::max)(l.parallaxInnerLayerThickness, 0.0) * kMultiLayerDepthUnit;
					a.innerLayerRefraction = (std::max)(l.parallaxRefractionScale, 0.0);
				}
				a.coat = true;
				a.coatWeight = Clamp01(l.parallaxEnvmapStrength);
				a.coatColor = { 1.0, 1.0, 1.0 };
				a.coatRoughness = specular ? a.roughness : kMultiLayerCoverRoughness;
				a.coatIor = kMultiLayerCoverIor;
				break;
			case SkyrimFunction::Snow:
				a.glint = true;
				a.glintDensity = kSnowGlintDensity;
				a.glintMicroRoughness = kSnowGlintMicroRoughness;
				a.glintFilterWidth = 1.0;
				break;
			case SkyrimFunction::Skin:
				if (arguments.shader.type == ShaderType::SkinTint) {
					a.baseColor = Tinted(a.baseColor, l.skinTintColor);
				}
				a.subsurface = true;
				a.thinWalled = false;
				a.subsurfaceWeight = l.subsurfaceRolloff > 0.0 ? Clamp01(l.subsurfaceRolloff) : kSkinSubsurfaceWeight;
				a.subsurfaceColor = { 1.0, 1.0, 1.0 };
				a.subsurfaceColorFromBase = true;
				a.subsurfaceColorTexture = s.softLight; // slot 2: the subsurface map
				a.subsurfaceRadius = kSkinSubsurfaceRadius;
				a.subsurfaceAnisotropy = 0.0;
				if (s.backlight.Present()) { // slot 7: the specular map, in place of the normal map's alpha
					a.specularWeightTexture = s.backlight;
					a.specularWeightNormalAlphaAmount = 0.0;
				}
				break;
			case SkyrimFunction::Hair:
				a.baseColor = Tinted(a.baseColor, l.hairTintColor);
				a.anisotropy = true;
				a.specularRoughnessAnisotropy = kHairAnisotropy;
				a.anisotropyRotationCosSin = { 1.0, 0.0 }; // rough along the tangent (u): strands run along v
				break;
			case SkyrimFunction::Eye:
				a.coat = true;
				a.coatWeight = Clamp01(l.eyeCubemapScale);
				a.coatColor = { 1.0, 1.0, 1.0 };
				a.coatRoughness = kEyeCorneaRoughness;
				a.coatIor = kEyeCorneaIor;
				a.coatWeightTexture = s.environmentMask; // slot 5: where the cornea is
				break;
			default: break;
			}
		}

		std::atomic<uint8_t> g_pbrStructure{ static_cast<uint8_t>(SkyrimPbrStructure::Exact) };

		double F0ToIor(double f0) {
			const double s = std::sqrt(std::clamp(f0, 1.0e-6, 0.9999));
			return (1.0 + s) / (1.0 - s);
		}

		// skyrim_pbr (OP11.5b; provisional values, the plan's §13 "OP11.5b choices"): the raw record's values over the surface part's
		// reads (base, normal, RMAOS, feature maps, emissive, displacement as the host bound them), replacing what the surface part's
		// OpenPBR values set. Community Shaders' own semantics: the specular level is the dielectric's F0 and the coat's specular
		// level the coat's; roughness is the RMAOS red channel times the roughness scale; a metal's F0 is its base colour. The
		// material object's projected material is not drawn (W290); its glint is read as today's lowering reads it. Structure
		// (Full, D182 (c)): the coat, fuzz and
		// subsurface are always present, weighted by the record (zero where it states none), so the closed set depends on reads,
		// coverage, sides and the glint only. The glint has no neutral value (a glint lobe is not the smooth one), so it stays
		// structure.
		void ApplyPbr(const SkyrimMaterialArguments& arguments, OpenPBRSurfaceArguments& a) {
			const SurfaceInputs& s = arguments.surface;
			const OpenPBRValues& v = s.values;
			const CommunityShadersPbrInputs& p = arguments.pbr;
			const bool full = GetSkyrimPbrStructure() == SkyrimPbrStructure::Full;
			const bool set = p.record == CommunityShadersRecord::TextureSet;
			const bool triplanar = s.objectTriplanar;

			a.baseColor = Scaled(v.baseColor, v.baseWeight);
			a.metalness = s.metalness.Present() ? 1.0 : Clamp01(v.baseMetalness);
			a.roughness = std::clamp((std::max)(p.roughnessScale, 0.0), 0.04, 1.0);
			a.diffuseRoughness = 0.0;
			const double level = std::clamp(p.specularLevel, 0.0, 0.9999);
			a.dielectricF0 = { level, level, level };
			a.metalF0Scale = 1.0;
			a.metalEdgeTint.reset();
			a.anisotropy = false;
			a.thinFilm = false;
			a.transmission = false;
			a.transmissionVolume = false;

			// The coat: a texture set's strength, colour, roughness and specular level; feature map 0's colour and weight.
			const bool coatTextured = s.coatWeight.Present() || s.coatColor.Present() || s.coatRoughness.Present();
			const double coatWeight = set ? Clamp01(p.coatStrength) : 0.0;
			a.coat = full || coatWeight > 0.0 || coatTextured;
			a.dielectricF0UnderCoat.reset();
			if (a.coat) {
				a.coatWeight = coatWeight;
				a.coatColor = set ? p.coatColor : std::array<double, 3>{ 1.0, 1.0, 1.0 };
				a.coatRoughness = Clamp01(p.coatRoughness);
				a.coatIor = F0ToIor(p.coatSpecularLevel);
				a.coatWeightTexture = triplanar ? TextureSlot{} : s.coatWeight;
				a.coatColorTexture = triplanar ? TextureSlot{} : s.coatColor;
				a.coatRoughnessTexture = triplanar ? TextureSlot{} : s.coatRoughness;
				// Under the coat the dielectric's IOR is relative to the coat's (OpenPBR 1.1 §5).
				const double relative = F0ToIor(level) / (std::max)(a.coatIor, 1.0e-3);
				const double under = (std::min)(IorToF0((std::max)(relative, 1.0 / (std::max)(relative, 1.0e-6))), 0.9999);
				a.dielectricF0UnderCoat = std::array<double, 3>{ under, under, under };
			}
			// The fuzz: a texture set's weight and colour; feature map 1's.
			const bool fuzzTextured = s.fuzzWeight.Present() || s.fuzzColor.Present() || s.fuzzRoughness.Present();
			const double fuzzWeight = set ? Clamp01(p.fuzzWeight) : 0.0;
			a.fuzz = full || fuzzWeight > 0.0 || fuzzTextured;
			if (a.fuzz) {
				a.fuzzWeight = fuzzWeight;
				a.fuzzColor = set ? p.fuzzColor : std::array<double, 3>{ 1.0, 1.0, 1.0 };
				a.fuzzRoughness = Clamp01(v.fuzzRoughness);
				a.fuzzWeightTexture = triplanar ? TextureSlot{} : s.fuzzWeight;
				a.fuzzColorTexture = triplanar ? TextureSlot{} : s.fuzzColor;
				a.fuzzRoughnessTexture = triplanar ? TextureSlot{} : s.fuzzRoughness;
			}
			// A feature map reads as Community Shaders packs it (rgb the colour, alpha the weight, data), present or absent, one
			// read of one file (OpenPBRSurfaceArguments::absent*, *WeightInColorAlpha), so a material with a feature map and one
			// without share a family: the closed set does not multiply by the feature maps.
			{
				for (auto [texture, absent] : { std::pair{ &a.coatColorTexture, &a.absentCoatColor }, std::pair{ &a.fuzzColorTexture, &a.absentFuzzColor } }) {
					TextureSlot packed = texture->Present() ? *texture : TextureSlot{};
					packed.colorSpace = ColorSpace::Data;
					packed.channels = { 0, 1, 2, 3 };
					*absent = TextureSlot{ .colorSpace = ColorSpace::Data };
					if (texture->Present()) *texture = packed;
				}
				a.coatWeightInColorAlpha = true;
				a.fuzzWeightInColorAlpha = true;
				a.coatWeightTexture = {};
				a.fuzzWeightTexture = {};
			}
			// The subsurface: a texture set's opacity and colour, a NIF patch's behind its subsurface flags; volumetric, the radius
			// OpenPBR's default (today's lowering, W291).
			const bool subsurfaceStated = set || (p.record == CommunityShadersRecord::NifTexture && (p.subsurface || p.subsurfaceFoliage));
			const double subsurfaceWeight = subsurfaceStated ? Clamp01(p.subsurfaceOpacity) : 0.0;
			a.subsurface = full || subsurfaceWeight > 0.0;
			a.thinWalled = v.geometryThinWalled;
			a.subsurfaceColorFromBase = false;
			a.subsurfaceColorTexture = {};
			if (a.subsurface) {
				a.subsurfaceWeight = subsurfaceWeight;
				a.subsurfaceColor = p.subsurfaceColor;
				for (int c = 0; c < 3; ++c) {
					a.subsurfaceRadius[c] = static_cast<double>(static_cast<float>(v.subsurfaceRadiusScale[c]) * static_cast<float>(v.subsurfaceRadius));
				}
				a.subsurfaceAnisotropy = v.subsurfaceScatterAnisotropy;
			}
			// The glint (structure): the material object's when it draws, else the record's. CS's Glints2023 parameters as the slab
			// glint, moment matched (SARP's CommunityShadersGlintParameters::ToSlabGlint, BF-29).
			const CommunityShadersGlint* glint = p.materialObject && CommunityShadersGlintRenders(p.materialGlint) ? &p.materialGlint
				: CommunityShadersGlintRenders(p.glint) ? &p.glint : nullptr;
			a.glint = glint != nullptr;
			if (glint) {
				const double sqrt6 = std::sqrt(6.0);
				a.glintDensity = std::exp(std::clamp(glint->logMicrofacetDensity, 1.0, 40.0)) / 0.8660254037844386;
				a.glintMicroRoughness = std::clamp(std::clamp(glint->microfacetRoughness, 0.005, 0.3) / sqrt6, 1.0e-3, 1.0);
				a.glintFilterWidth = 0.5 * (std::max)(glint->screenSpaceScale, 1.0) / sqrt6;
			}
		}

	} // namespace

	bool CommunityShadersGlintRenders(const CommunityShadersGlint& glint) {
		return glint.enabled && std::clamp(glint.logMicrofacetDensity, 1.0, 40.0) > 1.1;
	}

	void SetSkyrimPbrStructure(SkyrimPbrStructure structure) { g_pbrStructure.store(static_cast<uint8_t>(structure), std::memory_order_relaxed); }

	SkyrimPbrStructure GetSkyrimPbrStructure() { return static_cast<SkyrimPbrStructure>(g_pbrStructure.load(std::memory_order_relaxed)); }

	const char* ShaderTypeName(ShaderType type) {
		const size_t i = static_cast<size_t>(type);
		return i < kShaderTypeNames.size() ? kShaderTypeNames[i] : "UNKNOWN";
	}

	const char* SkyrimFunctionName(SkyrimFunction function) {
		const size_t i = static_cast<size_t>(function);
		return i < kFunctionNames.size() ? kFunctionNames[i] : "skyrim_unknown";
	}

	bool operator==(const SurfaceInputs& a, const SurfaceInputs& b) { return Bytes(a) == Bytes(b); }
	bool operator==(const SkyrimMaterialArguments& a, const SkyrimMaterialArguments& b) { return Bytes(a) == Bytes(b); }

	SkyrimFunctionChoice SkyrimFunctionFor(const SkyrimMaterialArguments& arguments) {
		SkyrimFunctionChoice choice;
		const ShaderInputs& s = arguments.shader;
		if (s.property == ShaderProperty::Lighting) {
			switch (s.type) {
			case ShaderType::Parallax:
			case ShaderType::ParallaxOcclusion: choice.selected = SkyrimFunction::Parallax; break;
			case ShaderType::GlowMap: choice.selected = SkyrimFunction::Glow; break;
			case ShaderType::EnvironmentMap: choice.selected = SkyrimFunction::EnvironmentMap; break;
			case ShaderType::MultiLayerParallax: choice.selected = SkyrimFunction::MultiLayerParallax; break;
			case ShaderType::Snow:
			case ShaderType::MultiIndexSnow: choice.selected = SkyrimFunction::Snow; break;
			case ShaderType::Face:
			case ShaderType::SkinTint: choice.selected = SkyrimFunction::Skin; break;
			case ShaderType::HairTint: choice.selected = SkyrimFunction::Hair; break;
			case ShaderType::Eye: choice.selected = SkyrimFunction::Eye; break;
			case ShaderType::MultiTextureLandscape:
			case ShaderType::LodLandscape:
			case ShaderType::LodLandscapeNoise:
			case ShaderType::MultiTextureLandscapeLodBlend: choice.selected = SkyrimFunction::Land; break;
			default: break;
			}
		}
		// The glow-map flag on another type draws its glow as the type does (OP11.1: 46 of SaveLab's 50 glow shapes set both).
		if (choice.selected == SkyrimFunction::Default && s.property == ShaderProperty::Lighting && (s.flags2 & kFlag2GlowMap) != 0) {
			choice.selected = SkyrimFunction::Glow;
		}
		// A height a host found or baked selects parallax on any type (OP11.1: SaveLab's parallax is all the host's).
		if (choice.selected == SkyrimFunction::Default && (arguments.surface.height.Present() || arguments.surface.heightFromBaseAlpha)) {
			choice.selected = SkyrimFunction::Parallax;
		}
		// A Community Shaders PBR record selects skyrim_pbr (OP11.5b), as does a surface part whose values are a PBR material's own
		// (a description's OpenPBR model without a record: built as the default from those values, counted).
		if (arguments.surface.openPBR || arguments.pbr.Present()) {
			choice.selected = SkyrimFunction::Pbr;
		}
		// OP11.4a: default, parallax and glow are built (one br_openpbr_surface call each, SkyrimSurfaceArguments), OP11.4b envmap,
		// OP11.5a multilayer parallax, snow, skin, hair and eye, OP11.5b pbr (with a record); land lowers as the default, counted.
		switch (choice.selected) {
		case SkyrimFunction::Pbr: choice.built = arguments.pbr.Present() ? SkyrimFunction::Pbr : SkyrimFunction::Default; break;
		case SkyrimFunction::Default:
		case SkyrimFunction::Parallax:
		case SkyrimFunction::Glow:
		case SkyrimFunction::EnvironmentMap:
		case SkyrimFunction::MultiLayerParallax:
		case SkyrimFunction::Snow:
		case SkyrimFunction::Skin:
		case SkyrimFunction::Hair:
		case SkyrimFunction::Eye: choice.built = choice.selected; break;
		default: choice.built = SkyrimFunction::Default; break;
		}
		choice.fallback = choice.selected != choice.built;
		return choice;
	}

	OpenPBRSurfaceArguments SkyrimSurfaceArguments(const SkyrimMaterialArguments& arguments) {
		const SurfaceInputs& s = arguments.surface;
		const OpenPBRValues& v = s.values;
		OpenPBRSurfaceArguments a;
		a.name = arguments.name.empty() ? std::string("material") : arguments.name;

		a.baseColorTexture = s.base;
		a.metalnessTexture = s.metalness;
		a.roughnessTexture = s.roughness;
		if (s.openPBR) {
			a.baseColor = Scaled(v.baseColor, v.baseWeight);
			a.metalness = Clamp01(v.baseMetalness);
			a.roughness = Clamp01(v.specularRoughness);
			// OpenPBR dielectric: specular_color * min(F0(ior) * specular_weight, 0.9999); a metal's F0 is specular_weight *
			// base_color, its edge tinted by specular_color through the F82 extension (OP10.2).
			const double weight = Clamp01(v.specularWeight);
			a.dielectricF0 = Scaled(v.specularColor, (std::min)(IorToF0(v.specularIor) * weight, 0.9999));
			a.metalF0Scale = weight;
			const bool tinted = v.specularColor[0] != 1.0 || v.specularColor[1] != 1.0 || v.specularColor[2] != 1.0;
			if (tinted && (v.baseMetalness > 0.0 || s.metalness.Present())) {
				a.metalEdgeTint = v.specularColor;
			}
			// Under the coat the dielectric's IOR is relative to the coat's (OP10.2, OpenPBR 1.1 §5).
			if (v.coatWeight > 0.0 || s.coatWeight.Present()) {
				const double relative = v.specularIor / (std::max)(v.coatIor, 1.0e-3);
				a.dielectricF0UnderCoat = Scaled(v.specularColor, (std::min)(IorToF0((std::max)(relative, 1.0 / (std::max)(relative, 1.0e-6))) * weight, 0.9999));
			}
			a.diffuseRoughness = Clamp01(v.baseDiffuseRoughness);
		} else {
			a.baseColor = v.baseColor;
			a.metalness = v.baseMetalness;
			a.roughness = v.specularRoughness;
			a.dielectricF0 = s.legacyF0;
			a.metalF0Scale = 1.0;
			a.diffuseRoughness = 0.0;
		}
		const bool triplanar = s.objectTriplanar;
		a.objectTriplanar = triplanar;
		a.objectTexelDensity = (std::max)(s.objectTexelDensity, 1.0e-6);

		// Emission: the legacy emissive (colour times factor, the texture multiplying it) when present, else OpenPBR's colour
		// times luminance.
		{
			const bool textured = s.emission.Present();
			const std::array<double, 3>& e = s.emissiveColor;
			const bool legacyNonZero = textured || e[0] > 0.0 || e[1] > 0.0 || e[2] > 0.0;
			if (legacyNonZero && s.emissiveFactor > 0.0) {
				a.emission = Scaled(e, s.emissiveFactor);
				if (textured) {
					a.emissionTexture = s.emission;
				}
			} else if (s.openPBR && v.emissionLuminance > 0.0) {
				a.emission = Scaled(v.emissionColor, v.emissionLuminance);
			} else {
				a.emission = { 0.0, 0.0, 0.0 };
			}
		}

		// Normal: an OpenGL-convention map (invertGreen) reads as stored in MaterialX's frame, whose B runs along -v in D3D
		// texture space, so a tangent-space map flips green unless it is OpenGL's. Object-space maps have no frame; under object
		// triplanar the flag is each plane's green sign.
		if (s.normal.texture.Present()) {
			a.normal = s.normal;
			const bool openGl = s.normal.invertGreen;
			a.normal.invertGreen = a.normal.objectSpace ? openGl : !openGl;
			if (triplanar && !a.normal.objectSpace) {
				a.normal.invertGreen = openGl;
			}
		}

		// Height: Reyes displacement from a height map, else parallax from the diffuse's alpha (which wins) or the map; none under
		// object triplanar.
		const bool hasHeight = s.height.Present() || (s.heightFromBaseAlpha && s.base.Present());
		if (hasHeight) {
			if (s.displacement) {
				a.heightTexture = s.height;
				a.heightTexture.channels = { 0, 1, 2, 3 };
				a.displacement = true;
				a.displacementMin = s.displacementMin;
				a.displacementMax = s.displacementMax;
				a.displacementScaleInput = "br.displacement_scale";
				a.heightUntransformed = s.displacementAtlas;
			} else if (!triplanar) {
				if (s.heightFromBaseAlpha && s.base.Present()) {
					a.heightTexture = s.base;
					a.heightTexture.channels = { 3, 1, 2, 3 };
				} else {
					a.heightTexture = s.height;
					a.heightTexture.channels = { 0, 1, 2, 3 };
				}
				a.heightScale = s.heightScale;
				a.parallaxScaleInput = "br.parallax_scale";
				a.parallaxStepsInput = "br.parallax_fade";
			}
		}

		a.coat = (s.openPBR && v.coatWeight > 0.0) || s.coatColor.Present() || s.coatWeight.Present() || s.coatRoughness.Present();
		if (a.coat) {
			a.coatWeight = Clamp01(v.coatWeight);
			a.coatColor = v.coatColor;
			a.coatRoughness = Clamp01(v.coatRoughness);
			if (!triplanar) {
				a.coatWeightTexture = s.coatWeight;
				a.coatColorTexture = s.coatColor;
				a.coatRoughnessTexture = s.coatRoughness;
			}
			a.coatIor = v.coatIor;
		}
		a.fuzz = (s.openPBR && v.fuzzWeight > 0.0) || s.fuzzColor.Present() || s.fuzzWeight.Present() || s.fuzzRoughness.Present();
		if (a.fuzz) {
			a.fuzzWeight = Clamp01(v.fuzzWeight);
			a.fuzzColor = v.fuzzColor;
			a.fuzzRoughness = Clamp01(v.fuzzRoughness);
			if (!triplanar) {
				a.fuzzWeightTexture = s.fuzzWeight;
				a.fuzzColorTexture = s.fuzzColor;
				a.fuzzRoughnessTexture = s.fuzzRoughness;
			}
		}

		a.glint = s.glint;
		a.glintDensity = s.glintDensity;
		a.glintMicroRoughness = s.glintMicroRoughness;
		a.glintFilterWidth = s.glintFilterWidth;

		// OpenPBR's optical inputs, as the open_pbr_surface mapping lowers them (D161).
		if (s.openPBR) {
			a.thinWalled = v.geometryThinWalled;
			if (v.specularRoughnessAnisotropy > 0.0) {
				a.anisotropy = true;
				a.specularRoughnessAnisotropy = Clamp01(v.specularRoughnessAnisotropy);
				a.anisotropyRotationCosSin = v.specularAnisotropyRotationCosSin;
			}
			if (v.thinFilmWeight > 0.0) {
				a.thinFilm = true;
				a.thinFilmWeight = Clamp01(v.thinFilmWeight);
				a.thinFilmThicknessNm = (std::max)(v.thinFilmThickness, 0.0) * 1000.0; // micrometres
				a.thinFilmIor = v.thinFilmIor;
			}
			if (v.subsurfaceWeight > 0.0) {
				a.subsurface = true;
				a.subsurfaceWeight = Clamp01(v.subsurfaceWeight);
				a.subsurfaceColor = v.subsurfaceColor;
				// The radius times its per-channel scale in single precision, as the parameters are stored.
				for (int c = 0; c < 3; ++c) {
					a.subsurfaceRadius[c] = static_cast<double>(static_cast<float>(v.subsurfaceRadiusScale[c]) * static_cast<float>(v.subsurfaceRadius));
				}
				a.subsurfaceAnisotropy = v.subsurfaceScatterAnisotropy;
			}
			if (v.transmissionWeight > 0.0) {
				a.transmission = true;
				a.transmissionWeight = Clamp01(v.transmissionWeight);
				const std::array<double, 3> color{ Clamp01(v.transmissionColor[0]), Clamp01(v.transmissionColor[1]), Clamp01(v.transmissionColor[2]) };
				a.transmissionColor = color;
				if (v.transmissionDispersionScale > 0.0) {
					a.transmissionDispersion = v.transmissionDispersionScale * 20.0 / (std::max)(v.transmissionDispersionAbbeNumber, 1.0e-3);
				}
				const bool volumeSubsurface = a.subsurface && !a.thinWalled;
				if (!a.thinWalled && !volumeSubsurface && v.transmissionDepth > 0.0) {
					a.transmissionVolume = true;
					a.transmissionColor = { 1.0, 1.0, 1.0 };
					const std::array<double, 3> scatter{ Clamp01(v.transmissionScatter[0]), Clamp01(v.transmissionScatter[1]), Clamp01(v.transmissionScatter[2]) };
					for (int c = 0; c < 3; ++c) {
						const double sigmaT = -std::log((std::max)(color[c], 1.0e-4)) / (std::max)(v.transmissionDepth, 1.0e-6);
						a.transmissionScattering[c] = scatter[c] * sigmaT;
						a.transmissionAbsorption[c] = sigmaT - a.transmissionScattering[c];
					}
					a.transmissionAnisotropy = v.transmissionScatterAnisotropy;
				}
			}
		}

		// Coverage: the transparency policy (BasicRenderer's PickTransparency) picks the mode; coverage is the geometry opacity
		// times the diffuse's alpha times the opacity texture's channel.
		const bool explicitBlend = s.alphaPolicy == AlphaPolicy::Blend;
		const bool transparent = s.opacity.Present() || explicitBlend || s.opacityFactor < 1.0 || s.alphaPolicy == AlphaPolicy::Mask;
		if (transparent) {
			const bool masked = ((!explicitBlend) && s.alphaCutoff > 0.0 && (s.opacity.Present() || s.base.Present())) || s.alphaPolicy == AlphaPolicy::Mask;
			a.alphaMode = masked ? AlphaMode::Mask : AlphaMode::Blend;
			a.opacity = Clamp01(v.geometryOpacity);
			a.coverageFromBaseAlpha = true;
			a.opacityTexture = s.opacity;
			if (triplanar && a.opacityTexture.Present()) {
				a.opacityTexture.channels[0] = 3; // the triplanar body reads opacity's alpha
			}
		}
		a.alphaCutoff = Clamp01(s.alphaCutoff);
		a.twoSided = s.forceTwoSided || s.baseAlphaVaries || s.opacityFactor < 1.0;

		if (s.occlusion.Present()) {
			a.occlusionTexture = s.occlusion;
			a.occlusionStrength = Clamp01(s.occlusionStrength);
		}

		// KHR_texture_transform: u' = c sx u + s sy v + o.x, v' = -s sx u + c sy v + o.y.
		const double c = std::cos(s.uvRotation);
		const double sn = std::sin(s.uvRotation);
		a.uvTransform.m = { c * s.uvScale[0], sn * s.uvScale[1], -sn * s.uvScale[0], c * s.uvScale[1] };
		a.uvTransform.offset = s.uvOffset;

		// skyrim_base (OP11.4a, Q7 (a), provisional): the values a lighting shader part states, over the surface part's. A Community
		// Shaders PBR material keeps its own values: with its record, skyrim_pbr's (OP11.5b, ApplyPbr); without one, the surface part's.
		const ShaderInputs& sh = arguments.shader;
		if (arguments.pbr.Present()) {
			ApplyPbr(arguments, a);
		} else if (sh.property == ShaderProperty::Lighting && !s.openPBR) {
			const LightingAttributes& l = sh.lighting;
			// Specular: the engine draws a highlight only with the specular flag; without it the surface part's rough dielectric
			// stays. Glossiness is a Blinn-Phong exponent n: Beckmann's alpha sqrt(2 / (n + 2)), taken as GGX's, is OpenPBR's
			// roughness squared. Specular colour times strength scales the dielectric's F0 of 0.04, masked by the normal map's
			// alpha (OP11.4b; the engine's specular mask) unless the host says its normal maps carry none.
			const bool specular = (sh.flags1 & kFlag1Specular) != 0;
			if (specular && !s.roughness.Present()) {
				const double n = (std::max)(l.glossiness, 0.0);
				a.roughness = std::clamp(std::pow(2.0 / (n + 2.0), 0.25), 0.02, 1.0);
				for (int c = 0; c < 3; ++c) {
					a.dielectricF0[c] = std::clamp(0.04 * (std::max)(l.specularColor[c], 0.0) * (std::max)(l.specularStrength, 0.0), 0.0, 1.0);
				}
			}
			// The specular mask (the normal map's alpha, OP11.4b): structure wherever a normal map is bound, and its amount a value
			// (1 with the specular flag, else 0), so specular and non-specular shapes share a program (the flag alone split them,
			// eight programs more in SaveLab).
			a.specularWeightFromNormalAlpha = s.normalAlphaSpecularMask && a.normal.texture.Present();
			a.specularWeightNormalAlphaAmount = specular ? 1.0 : 0.0;
			const SkyrimFunction built = SkyrimFunctionFor(arguments).built;
			// skyrim_envmap (OP11.4b, Q7 (a), provisional): the environment's reflection is the renderer's own; the mask (slot 5's
			// first channel) and the scale weight the dielectric's specular, F0 x mask x scale. The cubemap is not read (W281). The
			// mask, where bound, states the reflective areas in place of the normal map's alpha.
			if (built == SkyrimFunction::EnvironmentMap) {
				const double scale = (std::max)(l.environmentMapScale, 0.0);
				for (double& f : a.dielectricF0) f = std::clamp(f * scale, 0.0, 1.0);
				if (s.environmentMask.Present()) {
					a.specularWeightTexture = s.environmentMask;
					a.specularWeightNormalAlphaAmount = 0.0;
				}
			}
			// Q8 (OP11.4b, provisional): soft, rim and back lighting as thin-walled diffuse transmission, when the host turns it on.
			// The weight is the soft-lighting attribute (the engine's wrap amount) with the soft flag, else 0.5 for rim or back
			// lighting; the colour is the base colour times the soft-light map (slot 2) where bound. Rim power and the backlight
			// mask are not read (W282).
			const uint32_t lit = sh.flags2 & (kFlag2SoftLighting | kFlag2RimLighting | kFlag2BackLighting);
			if (s.softLightTransmission && lit != 0 && built != SkyrimFunction::Skin) { // skin's own subsurface wins (OP11.5a)
				const double weight = (sh.flags2 & kFlag2SoftLighting) != 0 ? Clamp01(l.softLighting) : 0.5;
				if (weight > 0.0) {
					a.subsurface = true;
					a.thinWalled = true;
					a.subsurfaceWeight = weight;
					a.subsurfaceColor = { 1.0, 1.0, 1.0 };
					a.subsurfaceColorFromBase = true;
					a.subsurfaceColorTexture = s.softLight;
					a.subsurfaceAnisotropy = 0.0;
				}
			}
			// Emission: the emissive colour times its multiple with the own-emit flag (the engine's), times the glow texture for a
			// glow map (skyrim_glow). A texture in the emission slot without the glow map is not drawn, as the engine does not.
			const bool glow = sh.type == ShaderType::GlowMap || (sh.flags2 & kFlag2GlowMap) != 0;
			if ((sh.flags1 & kFlag1OwnEmit) != 0 || glow) {
				const double m = (std::max)(l.emissiveMultiple, 0.0);
				a.emission = { (std::max)(l.emissiveColor[0], 0.0) * m, (std::max)(l.emissiveColor[1], 0.0) * m, (std::max)(l.emissiveColor[2], 0.0) * m };
				a.emissionTexture = glow ? s.emission : TextureSlot{};
			} else {
				a.emission = { 0.0, 0.0, 0.0 };
				a.emissionTexture = {};
			}
			// Sides (W267, provisional): the NIF's double-sided flag, as the engine draws them, not the diffuse alpha's variation;
			// a constant alpha below 1 (blended) stays two-sided.
			a.twoSided = (sh.flags2 & kFlag2DoubleSided) != 0 || s.opacityFactor < 1.0;
			ApplyFunction(built, arguments, specular, a);
		}
		return a;
	}

	std::optional<SkyrimRowFlags> SkyrimRowFlagsFor(const ShaderInputs& shader) {
		if (shader.property != ShaderProperty::Lighting) {
			return std::nullopt;
		}
		SkyrimRowFlags flags;
		flags.vertexAlpha = (shader.flags1 & kFlag1VertexAlpha) != 0;
		flags.zBufferWrite = (shader.flags2 & kFlag2ZBufferWrite) != 0;
		flags.decal = (shader.flags1 & kFlag1Decal) != 0;
		flags.dynamicDecal = (shader.flags1 & kFlag1DynamicDecal) != 0;
		return flags;
	}

	MaterialGraph BuildSkyrimMaterial(const SkyrimMaterialArguments& arguments) {
		// Every built function is one br_openpbr_surface call (SkyrimSurfaceArguments; W276).
		return BuildOpenPBRSurface(SkyrimSurfaceArguments(arguments));
	}

	void WriteSkyrimShaderInputs(const ShaderInputs& shader, std::string& out) {
		Writer w(out);
		Shader(w, const_cast<ShaderInputs&>(shader)); // Writer reads only
	}

	void WriteSkyrimMaterialArguments(const SkyrimMaterialArguments& arguments, std::string& out) {
		Writer w(out);
		w.U32(kMagic);
		w.U32(kSkyrimArgumentsVersion);
		All(w, const_cast<SkyrimMaterialArguments&>(arguments)); // Writer reads only
	}

	bool ReadSkyrimMaterialArguments(std::string_view bytes, SkyrimMaterialArguments& arguments) {
		Reader r(bytes);
		if (r.U32() != kMagic || r.U32() != kSkyrimArgumentsVersion || !r.ok()) {
			return false;
		}
		SkyrimMaterialArguments read;
		All(r, read);
		if (!r.ok() || !r.AtEnd()) {
			return false;
		}
		arguments = std::move(read);
		return true;
	}

} // namespace slab::mg::library::skyrim
