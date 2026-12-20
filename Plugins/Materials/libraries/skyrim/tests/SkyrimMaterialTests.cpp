// The Skyrim library's CPU tests (Materials_Overhaul_Plan.md §11.8, OP11.2): the argument block's serialization round trip and
// rejection, the function choice per lighting-shader type, and the builder's graph. That BuildSkyrimMaterial equals the
// description lowering for the same material is BasicRenderer's MaterialDescriptionGraphTests ("skyrim").

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>

#include "MaterialsSkyrim/SkyrimMaterial.h"
#include "SlabCore/MaterialGraph.h"
#include "SlabCore/MaterialGraphSerial.h"

namespace {

	namespace sk = slab::mg::library::skyrim;
	namespace library = slab::mg::library;

	void Require(bool condition, const std::string& message) {
		if (!condition) {
			throw std::runtime_error(message);
		}
	}

	library::TextureSlot Tex(const std::string& file, uint32_t uvSet = 0, slab::mg::ColorSpace space = slab::mg::ColorSpace::Data) {
		library::TextureSlot s;
		s.file = file;
		s.uvSet = uvSet;
		s.colorSpace = space;
		return s;
	}

	// Every field away from its default, so a field the serializer drops or reorders fails the round trip.
	sk::SkyrimMaterialArguments Full() {
		sk::SkyrimMaterialArguments a;
		a.name = "meshes/architecture/whiterun/wrwall01.nif:0";
		sk::ShaderInputs& s = a.shader;
		s.property = sk::ShaderProperty::Lighting;
		s.type = sk::ShaderType::MultiLayerParallax;
		s.flags1 = 0x80400209u;
		s.flags2 = 0x00208011u;
		s.alphaProperty = true;
		s.alphaFlags = 0x20ecu;
		s.alphaThreshold = 128;
		for (uint32_t i = 0; i < sk::kTextureSetSlots; ++i) s.textures[i] = "textures/t" + std::to_string(i) + ".dds";
		sk::LightingAttributes& l = s.lighting;
		l.uvOffset = { 0.25, -0.5 };
		l.uvScale = { 2.0, 3.0 };
		l.emissiveColor = { 0.1, 0.2, 0.3 };
		l.emissiveMultiple = 1.5;
		l.alpha = 0.75;
		l.glossiness = 42.0;
		l.specularColor = { 0.9, 0.8, 0.7 };
		l.specularStrength = 2.5;
		l.refractionStrength = 0.125;
		l.softLighting = 0.4;
		l.rimLightPower = 2.0;
		l.backLightPower = 0.5;
		l.subsurfaceRolloff = 0.3;
		l.environmentMapScale = 0.6;
		l.skinTintColor = { 0.5, 0.4, 0.3 };
		l.hairTintColor = { 0.2, 0.1, 0.05 };
		l.parallaxInnerLayerThickness = 4.0;
		l.parallaxRefractionScale = 0.7;
		l.parallaxInnerLayerTextureScale = { 1.5, 2.5 };
		l.parallaxEnvmapStrength = 0.4;
		l.eyeCubemapScale = 0.9;

		sk::SurfaceInputs& f = a.surface;
		f.openPBR = true;
		f.values.baseWeight = 0.9;
		f.values.baseColor = { 0.4, 0.5, 0.6 };
		f.values.baseMetalness = 0.25;
		f.values.specularRoughness = 0.45;
		f.values.coatWeight = 0.3;
		f.values.subsurfaceWeight = 0.2;
		f.values.subsurfaceRadius = 0.75;
		f.values.transmissionDepth = 0.1;
		f.values.thinFilmIor = 1.33;
		f.values.emissionLuminance = 2.0;
		f.values.geometryOpacity = 0.8;
		f.values.geometryThinWalled = true;
		f.legacyF0 = { 0.02, 0.03, 0.04 };
		f.base = Tex("textures/d.dds", 0, slab::mg::ColorSpace::SrgbRec709);
		f.base.channels = { 0, 1, 2, 3 };
		f.metalness = Tex("textures/rmaos.dds");
		f.metalness.channels[0] = 1;
		f.roughness = Tex("textures/rmaos.dds");
		f.emission = Tex("textures/g.dds", 1, slab::mg::ColorSpace::SrgbRec709);
		f.emissiveColor = { 1.0, 0.5, 0.25 };
		f.emissiveFactor = 3.0;
		f.normal.texture = Tex("textures/n.dds");
		f.normal.reconstructZ = true;
		f.normal.invertGreen = true;
		f.normal.negate = true;
		f.normal.scale = 0.8;
		f.occlusion = Tex("textures/rmaos.dds");
		f.occlusionStrength = 0.6;
		f.coatWeight = Tex("textures/cnr.dds");
		f.coatColor = Tex("textures/cnr2.dds");
		f.coatRoughness = Tex("textures/cnr3.dds");
		f.fuzzWeight = Tex("textures/f1.dds");
		f.fuzzColor = Tex("textures/f2.dds");
		f.fuzzRoughness = Tex("textures/f3.dds");
		f.height = Tex("textures/p.dds", 2);
		f.heightFromBaseAlpha = true;
		f.heightScale = 0.04;
		f.displacement = true;
		f.displacementMin = -1.0;
		f.displacementMax = 2.0;
		f.displacementAtlas = true;
		f.objectTriplanar = true;
		f.objectTexelDensity = 0.5;
		f.environmentMask = Tex("textures/m.dds", 1);
		f.softLight = Tex("textures/sk.dds", 0, slab::mg::ColorSpace::SrgbRec709);
		f.innerLayer = Tex("textures/inner.dds", 0, slab::mg::ColorSpace::SrgbRec709);
		f.backlight = Tex("textures/s.dds", 1);
		f.softLightTransmission = true;
		f.normalAlphaSpecularMask = false;
		f.glint = true;
		f.glintDensity = 5.0e5;
		f.glintMicroRoughness = 0.03;
		f.glintFilterWidth = 1.5;
		f.alphaPolicy = sk::AlphaPolicy::Mask;
		f.opacityFactor = 0.9;
		f.opacity = Tex("textures/o.dds");
		f.alphaCutoff = 0.33;
		f.forceTwoSided = true;
		f.baseAlphaVaries = true;
		f.uvOffset = { 0.1, 0.2 };
		f.uvScale = { 4.0, 5.0 };
		f.uvRotation = 0.3;
		a.identity = { 0x0123456789abcdefull, 7u, 0x15u, 3u };
		sk::CommunityShadersPbrInputs& r = a.pbr;
		r.record = sk::CommunityShadersRecord::TextureSet;
		r.roughnessScale = 0.7;
		r.displacementScale = 0.5;
		r.specularLevel = 0.05;
		r.subsurfaceColor = { 0.9, 0.3, 0.2 };
		r.subsurfaceOpacity = 0.4;
		r.coatColor = { 0.8, 0.9, 1.0 };
		r.coatStrength = 0.6;
		r.coatRoughness = 0.2;
		r.coatSpecularLevel = 0.03;
		r.innerLayerDisplacementOffset = 0.1;
		r.fuzzColor = { 0.5, 0.5, 0.7 };
		r.fuzzWeight = 0.3;
		r.emissive = r.parallax = r.subsurface = r.subsurfaceFoliage = true;
		r.glint = { true, 2.0, 20.0, 0.02, 1.0 };
		r.materialObject = true;
		r.baseColorScale = { 0.9, 0.8, 0.7 };
		r.materialRoughness = 0.5;
		r.materialSpecularLevel = 0.7;
		r.materialGlint = { true, 1.0, 30.0, 0.01, 3.0 };
		return a;
	}

	void TestRoundTrip() {
		const sk::SkyrimMaterialArguments full = Full();
		for (const sk::SkyrimMaterialArguments& a : { sk::SkyrimMaterialArguments{}, full }) {
			std::string bytes;
			sk::WriteSkyrimMaterialArguments(a, bytes);
			sk::SkyrimMaterialArguments read;
			Require(sk::ReadSkyrimMaterialArguments(bytes, read), "the block reads back");
			Require(read == a && read.shader == a.shader && read.identity == a.identity && read.surface == a.surface, "the block round-trips");
			std::string again;
			sk::WriteSkyrimMaterialArguments(read, again);
			Require(again == bytes, "equal blocks write equal bytes");
		}
		Require(!(full == sk::SkyrimMaterialArguments{}), "a changed block differs");
		std::printf("[pass] round trip\n");
	}

	void TestRejects() {
		std::string bytes;
		sk::WriteSkyrimMaterialArguments(Full(), bytes);
		sk::SkyrimMaterialArguments read;
		Require(!sk::ReadSkyrimMaterialArguments(std::string_view(bytes).substr(0, bytes.size() - 1), read), "a short buffer fails");
		Require(!sk::ReadSkyrimMaterialArguments(bytes + '\0', read), "a long buffer fails");
		std::string other = bytes;
		other[4] = static_cast<char>(sk::kSkyrimArgumentsVersion + 1u);
		Require(!sk::ReadSkyrimMaterialArguments(other, read), "another version fails");
		std::string badEnum = bytes;
		// The shader type follows magic, version, the name's length and bytes, and the property.
		const size_t typeAt = 8 + 4 + Full().name.size() + 4;
		badEnum[typeAt] = static_cast<char>(sk::ShaderType::Count);
		Require(!sk::ReadSkyrimMaterialArguments(badEnum, read), "an out-of-range type fails");
		std::printf("[pass] rejects\n");
	}

	void TestFunctions() {
		using F = sk::SkyrimFunction;
		const auto choose = [](sk::ShaderType type) {
			sk::SkyrimMaterialArguments a;
			a.shader.property = sk::ShaderProperty::Lighting;
			a.shader.type = type;
			return sk::SkyrimFunctionFor(a);
		};
		Require(choose(sk::ShaderType::Default).selected == F::Default && !choose(sk::ShaderType::Default).fallback, "DEFAULT: the default");
		Require(choose(sk::ShaderType::LodObjectsHd).selected == F::Default, "LODOBJECTSHD: the default");
		Require(choose(sk::ShaderType::EnvironmentMap).selected == F::EnvironmentMap, "ENVMAP: envmap");
		Require(choose(sk::ShaderType::GlowMap).selected == F::Glow, "GLOWMAP: glow");
		Require(choose(sk::ShaderType::ParallaxOcclusion).selected == F::Parallax, "PARALLAXOCC: parallax");
		Require(choose(sk::ShaderType::MultiIndexSnow).selected == F::Snow, "MULTIINDEXSNOW: snow");
		Require(choose(sk::ShaderType::Face).selected == F::Skin && choose(sk::ShaderType::HairTint).selected == F::Hair &&
			choose(sk::ShaderType::Eye).selected == F::Eye, "actor types");
		Require(choose(sk::ShaderType::LodLandscape).selected == F::Land, "land types");
		for (uint32_t t = 0; t < static_cast<uint32_t>(sk::ShaderType::Count); ++t) {
			const sk::SkyrimFunctionChoice c = choose(static_cast<sk::ShaderType>(t));
			const bool built = c.selected != F::Pbr && c.selected != F::Land;
			Require(c.built == (built ? c.selected : F::Default) && c.fallback == !built,
				"OP11.5a builds every function but pbr and land, and says when it falls back");
		}
		sk::SkyrimMaterialArguments glowFlag;
		glowFlag.shader.property = sk::ShaderProperty::Lighting;
		glowFlag.shader.flags2 = sk::kFlag2GlowMap;
		Require(sk::SkyrimFunctionFor(glowFlag).selected == F::Glow, "the glow-map flag selects glow on DEFAULT");
		sk::SkyrimMaterialArguments unknown;
		unknown.shader.type = sk::ShaderType::GlowMap;
		Require(sk::SkyrimFunctionFor(unknown).selected == F::Default, "no shader property known: the type is not read");
		sk::SkyrimMaterialArguments height;
		height.surface.height = Tex("textures/p.dds");
		Require(sk::SkyrimFunctionFor(height).selected == F::Parallax, "a host's height selects parallax on DEFAULT");
		sk::SkyrimMaterialArguments pbr;
		pbr.surface.openPBR = true;
		Require(sk::SkyrimFunctionFor(pbr).selected == F::Pbr, "PBR values select pbr");
		Require(std::string(sk::SkyrimFunctionName(F::MultiLayerParallax)) == "skyrim_multilayer_parallax" &&
			std::string(sk::ShaderTypeName(sk::ShaderType::MultiTextureLandscapeLodBlend)) == "MULTITEXTURELANDSCAPELODBLEND", "names");
		std::printf("[pass] functions\n");
	}

	void TestBuild() {
		for (const sk::SkyrimMaterialArguments& a : { sk::SkyrimMaterialArguments{}, Full() }) {
			const std::string g = slab::mg::SerializeMaterialGraph(sk::BuildSkyrimMaterial(a));
			Require(g == slab::mg::SerializeMaterialGraph(library::BuildOpenPBRSurface(sk::SkyrimSurfaceArguments(a))),
				"skyrim_default is br_openpbr_surface called with the surface part");
			Require(!g.empty(), "a graph");
		}
		// The shader part is recorded, not read, in OP11.2: changing it leaves the graph as it was.
		sk::SkyrimMaterialArguments a = Full();
		const std::string before = slab::mg::SerializeMaterialGraph(sk::BuildSkyrimMaterial(a));
		a.shader.type = sk::ShaderType::Default;
		a.shader.lighting.glossiness = 10.0;
		a.identity.semanticFamily = 99u;
		Require(slab::mg::SerializeMaterialGraph(sk::BuildSkyrimMaterial(a)) == before, "the shader part and the identity are not graph input yet");
		// Spot checks of the lowering's rules.
		const library::OpenPBRSurfaceArguments s = sk::SkyrimSurfaceArguments(Full());
		Require(s.displacement && s.heightUntransformed && s.heightTexture.file == "textures/p.dds", "displacement reads the height map");
		Require(s.alphaMode == slab::mg::AlphaMode::Mask && s.twoSided && s.opacityTexture.channels[0] == 3, "mask, two-sided, triplanar opacity alpha");
		Require(s.normal.invertGreen, "triplanar keeps the OpenGL flag as each plane's green sign");
		Require(s.coat && s.coatWeightTexture.file.empty(), "triplanar drops the coat textures, keeps the coat");
		sk::SkyrimMaterialArguments parallax;
		parallax.surface.base = Tex("textures/d.dds", 0, slab::mg::ColorSpace::SrgbRec709);
		parallax.surface.heightFromBaseAlpha = true;
		const library::OpenPBRSurfaceArguments p = sk::SkyrimSurfaceArguments(parallax);
		Require(p.heightTexture.file == "textures/d.dds" && p.heightTexture.channels[0] == 3 && !p.displacement && p.parallaxScaleInput == "br.parallax_scale",
			"height from the diffuse's alpha is parallax on channel 3");
		std::printf("[pass] build\n");
	}

	// skyrim_base (OP11.4a): a lighting shader part's values over a legacy surface part.
	void TestSkyrimBase() {
		sk::SkyrimMaterialArguments a;
		a.surface.base = Tex("textures/d.dds", 0, slab::mg::ColorSpace::SrgbRec709);
		a.surface.emission = Tex("textures/g.dds", 0, slab::mg::ColorSpace::SrgbRec709);
		a.surface.emissiveColor = { 1.0, 1.0, 1.0 };
		a.surface.alphaPolicy = sk::AlphaPolicy::Mask;
		a.surface.baseAlphaVaries = true;
		const library::OpenPBRSurfaceArguments none = sk::SkyrimSurfaceArguments(a);
		Require(none.twoSided && none.emissionTexture.file == "textures/g.dds" && none.roughness == a.surface.values.specularRoughness,
			"no shader part: the surface part's lowering");
		sk::ShaderInputs& sh = a.shader;
		sh.property = sk::ShaderProperty::Lighting;
		sh.flags1 = sk::kFlag1Specular | sk::kFlag1OwnEmit;
		sh.lighting.glossiness = 80.0;
		sh.lighting.specularColor = { 1.0, 0.5, 0.25 };
		sh.lighting.specularStrength = 2.0;
		sh.lighting.emissiveColor = { 0.5, 0.25, 0.0 };
		sh.lighting.emissiveMultiple = 2.0;
		library::OpenPBRSurfaceArguments s = sk::SkyrimSurfaceArguments(a);
		Require(std::abs(s.roughness - std::pow(2.0 / 82.0, 0.25)) < 1e-12, "roughness from glossiness");
		Require(std::abs(s.dielectricF0[0] - 0.08) < 1e-12 && std::abs(s.dielectricF0[1] - 0.04) < 1e-12 && std::abs(s.dielectricF0[2] - 0.02) < 1e-12,
			"F0 from specular colour and strength");
		Require(s.emission[0] == 1.0 && s.emission[1] == 0.5 && s.emission[2] == 0.0 && !s.emissionTexture.Present(),
			"own emit: colour times multiple, no texture without a glow map");
		Require(!s.twoSided, "one-sided without the double-sided flag, whatever the diffuse alpha (W267)");
		sh.flags2 = sk::kFlag2DoubleSided | sk::kFlag2GlowMap;
		s = sk::SkyrimSurfaceArguments(a);
		Require(s.twoSided && s.emissionTexture.file == "textures/g.dds", "double-sided flag; glow map reads the emission texture");
		sh.flags1 = 0;
		sh.flags2 = 0;
		s = sk::SkyrimSurfaceArguments(a);
		Require(s.roughness == none.roughness && s.dielectricF0 == none.dielectricF0 && s.emission[0] == 0.0, "no specular flag, no emit");
		std::printf("[pass] skyrim_base\n");
	}

	// OP11.4b: the normal map's alpha as specular mask, skyrim_envmap, Q8's transmission, the row's flag traits.
	void TestSkyrimInputs4b() {
		sk::SkyrimMaterialArguments a;
		a.surface.base = Tex("textures/d.dds", 0, slab::mg::ColorSpace::SrgbRec709);
		a.surface.normal.texture = Tex("textures/n.dds");
		sk::ShaderInputs& sh = a.shader;
		sh.property = sk::ShaderProperty::Lighting;
		library::OpenPBRSurfaceArguments s = sk::SkyrimSurfaceArguments(a);
		Require(s.specularWeightFromNormalAlpha && s.specularWeightNormalAlphaAmount == 0.0 && !s.specularWeightTexture.Present() &&
				!s.subsurface,
			"no specular flag: the mask's structure with amount 0");
		const std::string unflagged = slab::mg::SerializeMaterialGraph(sk::BuildSkyrimMaterial(a));
		sh.flags1 = sk::kFlag1Specular;
		s = sk::SkyrimSurfaceArguments(a);
		Require(s.specularWeightFromNormalAlpha && s.specularWeightNormalAlphaAmount == 1.0, "the specular flag masks F0 by the normal map's alpha");
		const std::string masked = slab::mg::SerializeMaterialGraph(sk::BuildSkyrimMaterial(a));
		Require(masked.find("specular_normal_alpha_amount") != std::string::npos &&
				unflagged.find("specular_normal_alpha_amount") != std::string::npos,
			"the flag is a value: specular and non-specular shapes carry the same mask structure");
		a.surface.normalAlphaSpecularMask = false;
		s = sk::SkyrimSurfaceArguments(a);
		Require(!s.specularWeightFromNormalAlpha, "a host without the mask clears it");
		Require(slab::mg::SerializeMaterialGraph(sk::BuildSkyrimMaterial(a)) != masked, "the mask is structure");
		a.surface.normalAlphaSpecularMask = true;

		// skyrim_envmap: F0 times the scale; the mask, where bound, in place of the normal's alpha.
		sh.type = sk::ShaderType::EnvironmentMap;
		sh.lighting.environmentMapScale = 2.0;
		s = sk::SkyrimSurfaceArguments(a);
		Require(sk::SkyrimFunctionFor(a).built == sk::SkyrimFunction::EnvironmentMap, "ENVMAP builds skyrim_envmap");
		Require(std::abs(s.dielectricF0[0] - 0.08) < 1e-12 && s.specularWeightFromNormalAlpha && !s.specularWeightTexture.Present(),
			"envmap without a mask: F0 x scale, the normal's alpha masks");
		a.surface.environmentMask = Tex("textures/m.dds");
		s = sk::SkyrimSurfaceArguments(a);
		Require(s.specularWeightTexture.file == "textures/m.dds" && s.specularWeightNormalAlphaAmount == 0.0,
			"the environment mask weights the specular in place of the normal's alpha");
		Require(slab::mg::SerializeMaterialGraph(sk::BuildSkyrimMaterial(a)).find("specular_weight_file") != std::string::npos, "the mask is read");
		sh.type = sk::ShaderType::Default;
		s = sk::SkyrimSurfaceArguments(a);
		Require(!s.specularWeightTexture.Present() && std::abs(s.dielectricF0[0] - 0.04) < 1e-12, "the mask and scale are envmap's alone");

		// Q8: soft lighting as thin-walled diffuse transmission, only when the host turns it on.
		sh.flags2 = sk::kFlag2SoftLighting;
		sh.lighting.softLighting = 0.4;
		a.surface.softLight = Tex("textures/sk.dds", 0, slab::mg::ColorSpace::SrgbRec709);
		s = sk::SkyrimSurfaceArguments(a);
		Require(!s.subsurface, "transmission off unless the host turns it on");
		a.surface.softLightTransmission = true;
		s = sk::SkyrimSurfaceArguments(a);
		Require(s.subsurface && s.thinWalled && std::abs(s.subsurfaceWeight - 0.4) < 1e-12 && s.subsurfaceColorFromBase &&
					s.subsurfaceColorTexture.file == "textures/sk.dds",
			"soft lighting: weight from the attribute, colour base x soft-light map");
		Require(!library::DiffuseTransmissionAvailable() ||
					slab::mg::SerializeMaterialGraph(sk::BuildSkyrimMaterial(a)).find("subsurface_color_file") != std::string::npos,
			"the map is read (with the diffuse transmission extension registered)");
		sh.flags2 = sk::kFlag2BackLighting;
		s = sk::SkyrimSurfaceArguments(a);
		Require(s.subsurface && s.subsurfaceWeight == 0.5, "back lighting alone: weight 0.5");
		sh.flags2 = sk::kFlag2SoftLighting;
		sh.lighting.softLighting = 0.0;
		s = sk::SkyrimSurfaceArguments(a);
		Require(!s.subsurface, "a zero soft-lighting attribute transmits nothing");

		// The row's flag traits.
		sk::ShaderInputs flags;
		Require(!sk::SkyrimRowFlagsFor(flags), "no lighting shader part: no flags");
		flags.property = sk::ShaderProperty::Lighting;
		flags.flags1 = sk::kFlag1Decal | sk::kFlag1DynamicDecal | sk::kFlag1VertexAlpha;
		const auto rf = sk::SkyrimRowFlagsFor(flags);
		Require(rf && rf->decal && rf->dynamicDecal && rf->vertexAlpha && !rf->zBufferWrite, "decal, dynamic decal, vertex alpha, no z-write");
		flags.flags1 = 0;
		flags.flags2 = sk::kFlag2ZBufferWrite;
		Require(sk::SkyrimRowFlagsFor(flags) == sk::SkyrimRowFlags{}, "z-write only: the defaults");
		std::printf("[pass] skyrim inputs (OP11.4b)\n");
	}

	// OP11.5a: skyrim_multilayer_parallax, skyrim_snow, skyrim_skin, skyrim_hair, skyrim_eye.
	void TestFunctions5a() {
		using F = sk::SkyrimFunction;
		const auto lit = [](sk::ShaderType type) {
			sk::SkyrimMaterialArguments a;
			a.surface.base = Tex("textures/d.dds", 0, slab::mg::ColorSpace::SrgbRec709);
			a.surface.normal.texture = Tex("textures/n.dds");
			a.shader.property = sk::ShaderProperty::Lighting;
			a.shader.type = type;
			return a;
		};
		const auto graphOf = [](const sk::SkyrimMaterialArguments& a) { return slab::mg::SerializeMaterialGraph(sk::BuildSkyrimMaterial(a)); };
		const std::string plain = graphOf(lit(sk::ShaderType::Default));

		// Multilayer parallax: the cover always; the inner layer where slot 6 is bound, its depth in the engine's 1/1024 units.
		sk::SkyrimMaterialArguments m = lit(sk::ShaderType::MultiLayerParallax);
		Require(sk::SkyrimFunctionFor(m).built == F::MultiLayerParallax && !sk::SkyrimFunctionFor(m).fallback, "MULTILAYERPARALLAX builds its function");
		m.shader.lighting.parallaxEnvmapStrength = 0.7;
		library::OpenPBRSurfaceArguments s = sk::SkyrimSurfaceArguments(m);
		Require(s.coat && std::abs(s.coatWeight - 0.7) < 1e-12 && s.coatIor == sk::kMultiLayerCoverIor && !s.innerLayerTexture.Present(),
			"the cover alone without slot 6");
		m.surface.innerLayer = Tex("textures/inner.dds", 0, slab::mg::ColorSpace::SrgbRec709);
		m.shader.lighting.parallaxInnerLayerThickness = 16.0;
		m.shader.lighting.parallaxRefractionScale = 0.5;
		m.shader.lighting.parallaxInnerLayerTextureScale = { 2.0, 3.0 };
		s = sk::SkyrimSurfaceArguments(m);
		Require(s.innerLayerTexture.file == "textures/inner.dds" && std::abs(s.innerLayerDepth - 16.0 / 1024.0) < 1e-15 && s.innerLayerRefraction == 0.5 &&
				s.innerLayerScale[1] == 3.0,
			"the inner layer's read, depth, refraction and scale");
		const std::string layered = graphOf(m);
		Require(layered.find("inner_layer_file") != std::string::npos && layered.find("inner_layer_refraction") != std::string::npos, "the inner layer is read");

		// Snow: a glint on the base.
		s = sk::SkyrimSurfaceArguments(lit(sk::ShaderType::MultiIndexSnow));
		Require(s.glint && s.glintDensity == sk::kSnowGlintDensity, "snow: the glint");

		// Skin: the tint (SKINTINT only), volumetric subsurface coloured by the base and slot 2, slot 7 as the specular mask.
		sk::SkyrimMaterialArguments k = lit(sk::ShaderType::SkinTint);
		k.shader.lighting.skinTintColor = { 0.5, 1.0, 1.0 };
		k.surface.softLight = Tex("textures/sk.dds", 0, slab::mg::ColorSpace::SrgbRec709);
		k.surface.backlight = Tex("textures/s.dds");
		k.surface.softLightTransmission = true;
		k.shader.flags2 = sk::kFlag2SoftLighting;
		k.shader.lighting.softLighting = 0.6;
		s = sk::SkyrimSurfaceArguments(k);
		const library::OpenPBRSurfaceArguments base = sk::SkyrimSurfaceArguments(lit(sk::ShaderType::Default));
		Require(std::abs(s.baseColor[0] - 0.5 * base.baseColor[0]) < 1e-12 && s.baseColor[1] == base.baseColor[1], "SKINTINT's tint");
		Require(s.subsurface && !s.thinWalled && s.subsurfaceWeight == sk::kSkinSubsurfaceWeight && s.subsurfaceColorFromBase &&
					s.subsurfaceColorTexture.file == "textures/sk.dds" && s.subsurfaceRadius == sk::kSkinSubsurfaceRadius,
			"skin: volumetric subsurface from the base and the subsurface map, not Q8's thin transmission");
		Require(s.specularWeightTexture.file == "textures/s.dds" && s.specularWeightNormalAlphaAmount == 0.0, "skin: slot 7 masks the specular");
		Require(!library::SubsurfaceAvailable() || graphOf(k).find("subsurface_color_file") != std::string::npos, "skin: the subsurface map is read");
		k.shader.lighting.subsurfaceRolloff = 0.3;
		Require(std::abs(sk::SkyrimSurfaceArguments(k).subsurfaceWeight - 0.3) < 1e-12, "skin: the rolloff weights the subsurface");
		sk::SkyrimMaterialArguments face = lit(sk::ShaderType::Face);
		face.shader.lighting.skinTintColor = { 0.5, 0.5, 0.5 };
		Require(sk::SkyrimSurfaceArguments(face).baseColor == base.baseColor && sk::SkyrimSurfaceArguments(face).subsurface, "FACE: no tint, subsurface");

		// Hair: the tint and anisotropy along the tangent.
		sk::SkyrimMaterialArguments h = lit(sk::ShaderType::HairTint);
		h.shader.lighting.hairTintColor = { 0.5, 0.25, 1.0 };
		s = sk::SkyrimSurfaceArguments(h);
		Require(std::abs(s.baseColor[1] - 0.25 * base.baseColor[1]) < 1e-12 && s.anisotropy && s.specularRoughnessAnisotropy == sk::kHairAnisotropy &&
					s.anisotropyRotationCosSin[0] == 1.0,
			"hair: tint and anisotropy");

		// Eye: the cornea as a coat, masked by slot 5.
		sk::SkyrimMaterialArguments e = lit(sk::ShaderType::Eye);
		e.shader.lighting.eyeCubemapScale = 0.4;
		e.surface.environmentMask = Tex("textures/m.dds");
		s = sk::SkyrimSurfaceArguments(e);
		Require(s.coat && std::abs(s.coatWeight - 0.4) < 1e-12 && s.coatIor == sk::kEyeCorneaIor && s.coatWeightTexture.file == "textures/m.dds" &&
					!s.specularWeightTexture.Present(),
			"eye: the cornea coat, masked by slot 5 (not envmap's mask)");

		// Each function is structure of its own; the default with the same block stays as it was.
		for (const sk::SkyrimMaterialArguments& a : { m, lit(sk::ShaderType::Snow), k, h, e }) {
			Require(graphOf(a) != plain, std::string(sk::SkyrimFunctionName(sk::SkyrimFunctionFor(a).built)) + " adds structure");
		}
		std::printf("[pass] functions 5a\n");
	}

	// skyrim_pbr (OP11.5b): the raw Community Shaders record selects and builds it. SkyrimPbrStructure::Exact (the default) builds
	// what the record turns on; under Full (a test switch, D193) the coat, fuzz and subsurface are always present, so the record's
	// values are not structure. Either way a feature map is one packed read.
	void TestPbr() {
		using F = sk::SkyrimFunction;
		sk::SkyrimMaterialArguments a;
		a.shader.property = sk::ShaderProperty::Lighting;
		a.surface.base = Tex("textures/d.dds", 0, slab::mg::ColorSpace::SrgbRec709);
		a.surface.metalness = Tex("textures/rmaos.dds", 1);
		a.pbr.record = sk::CommunityShadersRecord::TextureSet;
		a.pbr.roughnessScale = 0.5;
		a.pbr.specularLevel = 0.06;
		a.pbr.coatStrength = 0.0;
		Require(sk::SkyrimFunctionFor(a).selected == F::Pbr && sk::SkyrimFunctionFor(a).built == F::Pbr && !sk::SkyrimFunctionFor(a).fallback,
			"a Community Shaders record builds skyrim_pbr");
		sk::SkyrimMaterialArguments openPbrOnly;
		openPbrOnly.surface.openPBR = true;
		Require(sk::SkyrimFunctionFor(openPbrOnly).built == F::Default && sk::SkyrimFunctionFor(openPbrOnly).fallback,
			"PBR values without a record fall back to the default");

		Require(sk::GetSkyrimPbrStructure() == sk::SkyrimPbrStructure::Exact, "Exact is the default");
		sk::SetSkyrimPbrStructure(sk::SkyrimPbrStructure::Full);
		const library::OpenPBRSurfaceArguments s = sk::SkyrimSurfaceArguments(a);
		Require(s.coat && s.fuzz && s.subsurface && !s.glint && s.coatWeight == 0.0 && s.fuzzWeight == 0.0 && s.subsurfaceWeight == 0.0,
			"Full: coat, fuzz and subsurface present at weight 0");
		Require(s.coatWeightInColorAlpha && s.fuzzWeightInColorAlpha && s.absentCoatColor && s.absentFuzzColor, "feature maps read packed");
		Require(s.roughness == 0.5 && s.dielectricF0[0] == 0.06 && s.metalness == 1.0, "the record's roughness and specular level");

		const auto graphOf = [](const sk::SkyrimMaterialArguments& m) { return slab::mg::SerializeMaterialGraph(sk::BuildSkyrimMaterial(m)); };
		sk::SkyrimMaterialArguments valued = a;
		valued.pbr.coatStrength = 0.7;
		valued.pbr.fuzzWeight = 0.4;
		valued.pbr.subsurfaceOpacity = 0.5;
		valued.pbr.roughnessScale = 0.8;
		const auto names = [](const sk::SkyrimMaterialArguments& m) { // the graph's text with its numbers dropped: its structure and names
			std::string g = slab::mg::DumpMaterialGraph(sk::BuildSkyrimMaterial(m));
			std::erase_if(g, [](char c) { return (c >= '0' && c <= '9') || c == '.' || c == '-'; });
			return g;
		};
		Require(names(valued) == names(a), "Full: the record's weights are values");
		Require(graphOf(valued) != graphOf(a), "the values reach the graph");
		sk::SkyrimMaterialArguments glint = a;
		glint.pbr.glint.enabled = true;
		glint.pbr.glint.logMicrofacetDensity = 20.0;
		Require(sk::SkyrimSurfaceArguments(glint).glint && graphOf(glint) != graphOf(a), "a rendering glint is structure");

		sk::SetSkyrimPbrStructure(sk::SkyrimPbrStructure::Exact);
		const library::OpenPBRSurfaceArguments e = sk::SkyrimSurfaceArguments(a);
		const library::OpenPBRSurfaceArguments ev = sk::SkyrimSurfaceArguments(valued);
		Require(!e.coat && !e.fuzz && !e.subsurface && ev.coat && ev.fuzz && ev.subsurface && ev.coatWeightInColorAlpha, "Exact: what the record turns on");
		sk::SkyrimMaterialArguments mapped = a;
		mapped.surface.coatColor = mapped.surface.coatWeight = Tex("textures/f0.dds");
		Require(sk::SkyrimSurfaceArguments(mapped).coat, "Exact: feature map 0 turns the coat on");
		std::printf("[pass] pbr\n");
	}

} // namespace

int main() {
	int failed = 0;
	for (const auto& [name, test] : { std::pair{ "round trip", &TestRoundTrip }, std::pair{ "rejects", &TestRejects },
			 std::pair{ "functions", &TestFunctions }, std::pair{ "build", &TestBuild }, std::pair{ "skyrim_base", &TestSkyrimBase },
			 std::pair{ "skyrim inputs 4b", &TestSkyrimInputs4b }, std::pair{ "functions 5a", &TestFunctions5a }, std::pair{ "pbr", &TestPbr } }) {
		try {
			test();
		} catch (const std::exception& e) {
			std::printf("[FAIL] %s: %s\n", name, e.what());
			++failed;
		}
	}
	return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
