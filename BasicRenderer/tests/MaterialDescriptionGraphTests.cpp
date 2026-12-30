// MaterialDescription -> orgm_openpbr_surface graph (docs/material/Materials_Cutover.md stage 1). Every description of an
// importer-shaped corpus and of a seeded random sweep converts, compiles, evaluates as its source (CheckEquivalence) and
// generates HLSL; its f64 reference's occlusion (glTF's strength), glint and alpha and two-sided modes are checked against the
// description. Until stage 14e it was also compared closure by closure with the old SlabGraph lowering's normal form, which
// that stage deleted. Normals are not checked here; MaterialLibraryTests checks their decode and the parallax march.
// Registered kinds (stage 4e) use the example module's EXTERNAL_DIFFUSE. Textures are bound by source path only, so no GPU
// or asset is needed.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <cstring>
#include <fstream>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include "BasicRenderer/Assets/Material.h"
#include "BasicRenderer/Assets/MaterialDescription.h"
#include "BasicRenderer/Assets/Import/CLodCache.h"
#include "BasicRenderer/Assets/Import/ClusterLODMergedMesh.h"
#include "BasicRenderer/Assets/Import/USDMaterialCache.h"
#include "Assets/Import/USD/USDMaterialConversion.h"
#include "Assets/Import/USD/USDMaterialNetwork.h"
#include "Assets/Import/USD/USDMaterialShaders.h"
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdShade/material.h>
#include "ExampleMaterialKinds/ExampleKinds.h"
#include "Integrations/Materials/BrMaterialsExecutor.h"
#include "Integrations/Materials/MaterialDescriptionGraph.h"
#include "Integrations/Terrain/BrTerrain.h"
#include <ORGMaterials/ProviderLibrary.h>
#if defined(TERRAIN_EXAMPLES_DOCUMENT)
#include <ORGMaterials/MaterialsMtlx.h>
#endif
#include <ORGMaterials/Graph/MaterialCompiler.h>
#include <ORGMaterials/Graph/MaterialGraphSerial.h>
#include <ORGMaterials/Graph/MaterialHlsl.h>
#include <ORGMaterials/Graph/MaterialLibrary.h>
#include <ORGMaterials/Graph/MaterialProgram.h>
#include <ORGMaterials/Graph/MaterialProviders.h>
#include <ORGMaterials/Graph/MaterialReference.h>
#include <ORGMaterials/Slab/ParallelFor.h>
#include <ORGMaterials/Slab/SlabTables.h>
#include <ORGMaterials/Slab/SlabThinMedium.h>

using br::materials::BuildMaterialDescriptionGraph;
using br::materials::MaterialDescriptionGraph;
namespace Approx = br::materials::DescriptionGraphApproximation;

namespace {

	void Require(bool condition, const std::string& message) {
		if (!condition) {
			throw std::runtime_error(message);
		}
	}

	// The terrain module's provider library (Plugins/Terrain/shaders/terrain_providers.mtlx), under the host's TerrainHost/ root.
	// Eight providers: seven custom nodes and the record list terrain.layers (OP9.4).
	const ::org::materials::ProviderLibrary& TerrainLibrary() {
		static const ::org::materials::ProviderLibrary library = [] {
			auto l = ::org::materials::LoadProviderLibrary(TERRAIN_PROVIDER_LIBRARY, "TerrainHost/");
			Require(!l.HasErrors() && l.providers.size() == 8u, "the terrain provider library does not load (" + std::to_string(l.providers.size()) + " providers):\n" + org::materials::graph::FormatDiagnostics(l.diagnostics));
			return l;
		}();
		return library;
	}

	org::materials::graph::ProviderRegistry& Host() {
		static org::materials::graph::ProviderRegistry registry = [] {
			org::materials::graph::ProviderRegistry r;
			org::materials::graph::RegisterHostProviders(r);
			for (const char* name : { br::materials::kParallaxScaleInput, br::materials::kParallaxFadeInput }) {
				org::materials::graph::ProviderRegistration p;
				p.name = name;
				p.type = { org::materials::graph::BaseType::Float, org::materials::graph::Space::None };
				r.Register(std::move(p));
			}
			// The terrain program's nodes, from the terrain module's provider library as BasicRenderer registers it (OP8.2; BrTerrain.cpp
			// RegisterBrTerrainProviders).
			for (const auto& p : TerrainLibrary().providers) r.Register(p);
			return r;
		}();
		return registry;
	}

	org::materials::graph::CompileOptions Options() {
		org::materials::graph::CompileOptions o;
		o.families.push_back(org::materials::graph::library::OpenPBRSurfaceFamily());
		return o;
	}

	// The stored texel of a file: a fixed RGBA in (0.05, 0.95) from the name. The reference decodes what it is given, so an
	// sRGB read is handed the encoded texel.
	std::array<double, 4> Texel(const std::string& file) {
		uint64_t h = 1469598103934665603ull;
		for (const char c : file) {
			h = (h ^ static_cast<uint8_t>(c)) * 1099511628211ull;
		}
		std::array<double, 4> t{};
		for (double& x : t) {
			h = h * 6364136223846793005ull + 1442695040888963407ull;
			x = 0.05 + 0.9 * static_cast<double>(h >> 11) / static_cast<double>(1ull << 53);
		}
		return t;
	}

	double SrgbEncode(double x) { return x <= 0.0031308 ? x * 12.92 : 1.055 * std::pow(x, 1.0 / 2.4) - 0.055; }

	org::materials::graph::ReferenceInputs NewInputs() {
		org::materials::graph::ReferenceInputs in;
		in.sample.values["uv0"] = org::materials::graph::Value::Vector2(0.31, 0.72);
		in.sample.values["uv1"] = org::materials::graph::Value::Vector2(0.6, 0.15);
		in.sample.values["color0"] = org::materials::graph::Value::Color3(1.0, 1.0, 1.0); // no vertex colour
		in.sample.values["Nworld"] = org::materials::graph::Value::Vector3(0.0, 0.0, 1.0);
		in.sample.values["Tworld"] = org::materials::graph::Value::Vector3(1.0, 0.0, 0.0);
		in.sample.values["Bworld"] = org::materials::graph::Value::Vector3(0.0, 1.0, 0.0);
		in.sample.values["Pobject"] = org::materials::graph::Value::Vector3(0.37, -1.21, 2.05); // object triplanar (stage 4d)
		in.sample.values["Nobject"] = org::materials::graph::Value::Vector3(0.3, -0.5, 0.81);
		org::materials::graph::library::AddLibraryCustomTwins(in);
		in.texels = [](const org::materials::graph::TextureQuery& q) -> std::optional<std::array<double, 4>> {
			if (q.file.empty()) {
				return std::array<double, 4>{ 1.0, 1.0, 1.0, 1.0 };
			}
			std::array<double, 4> t = Texel(q.file);
			if (q.colorSpace == org::materials::graph::ColorSpace::SrgbRec709) {
				for (int c = 0; c < 3; ++c) {
					t[c] = SrgbEncode(t[c]);
				}
			}
			return t;
		};
		return in;
	}

	bool Near(double a, double b) { return std::abs(a - b) <= 1e-7 * (1.0 + std::abs(b)); }

	std::string Num(double v) {
		char buffer[64];
		std::snprintf(buffer, sizeof(buffer), "%.9g", v);
		return buffer;
	}

	void Compare(double a, double b, const std::string& what) { Require(Near(a, b), what + ": got " + Num(a) + ", expected " + Num(b)); }

	struct Stats {
		uint32_t materials = 0;
		uint32_t covered = 0;
		std::set<uint64_t> programs;
		std::set<uint64_t> families;
		std::map<uint32_t, uint32_t> classes;
	};

	// Converts, compiles, checks the compile against the source, generates HLSL and checks the reference's occlusion, glint and modes.
	void Check(const MaterialDescription& desc, const std::string& what, Stats& stats) {
		const MaterialDescriptionGraph converted = BuildMaterialDescriptionGraph(desc);
		const org::materials::graph::MaterialGraph& g = converted.graph;
		const std::string label = what + " (" + desc.name + ")";
		const org::materials::graph::CompileResult r = org::materials::graph::CompileMaterial(g, Host(), Options());
		Require(r.Ok() && !org::materials::graph::HasErrors(r.diagnostics), label + ": does not compile:\n" + org::materials::graph::FormatDiagnostics(r.diagnostics));
		org::materials::graph::EquivalenceOptions exact;
		exact.tables = &org::materials::slab::BakedSlabTables();
		const org::materials::graph::EquivalenceReport e = org::materials::graph::CheckEquivalence(g, *r.program, r.instance, Host(), NewInputs(), exact);
		Require(e.equal && e.compared > 0, label + ": the program does not evaluate as the graph: " + e.mismatch);
		const org::materials::graph::GeneratedProgram hlsl = org::materials::graph::GenerateProgramHlsl(*r.program, Host());
		Require(hlsl.ok, label + ": no HLSL:\n" + org::materials::graph::FormatDiagnostics(hlsl.diagnostics));
		++stats.materials;
		stats.covered += converted.Covered() ? 1u : 0u;
		stats.programs.insert(r.program->hash.value);
		if (r.program->family.valid) {
			stats.families.insert(r.program->family.id);
		}
		++stats.classes[static_cast<uint32_t>(r.program->coverage.cls)];

		const org::materials::graph::LinkResult link = org::materials::graph::Link(g, Host());
		org::materials::graph::MaterialReference reference(g, link, NewInputs(), &org::materials::slab::BakedSlabTables());
		const org::materials::graph::ReferenceMaterial now = reference.EvaluateMaterial();
		Require(!org::materials::graph::HasErrors(now.diagnostics), label + ": the reference reports errors:\n" + org::materials::graph::FormatDiagnostics(now.diagnostics));
		Require(std::any_of(now.closures.begin(), now.closures.end(), [](const org::materials::graph::ReferenceClosure& c) { return c.glint; }) == desc.glintEnabled,
			label + ": glint");

		// Occlusion: glTF's strength, 1 + strength (texel - 1).
		double occlusion = 1.0;
		if (HasMaterialTextureBinding(desc.aoMap)) {
			const std::array<double, 4> t = Texel(desc.aoMap.sourcePath);
			const uint32_t channel = desc.aoMap.channels.empty() ? 0u : (std::min)(desc.aoMap.channels[0], 3u);
			const double strength = std::clamp<double>(desc.aoMap.factor.Get(), 0.0, 1.0);
			occlusion = 1.0 + strength * (t[channel] - 1.0);
		}
		Compare(now.occlusion, occlusion, label + ": occlusion");

		// The modes the description picks.
		const TransparencyPick transparency = PickTransparency(desc);
		const org::materials::graph::AlphaMode mode =
			!transparency.isTransparent ? org::materials::graph::AlphaMode::Opaque : transparency.masked ? org::materials::graph::AlphaMode::Mask : org::materials::graph::AlphaMode::Blend;
		Require(now.alphaMode == mode, label + ": alpha mode");
		Require(now.twoSided == PickDescriptionDoubleSided(desc), label + ": two-sided");
		if (mode == org::materials::graph::AlphaMode::Mask) {
			Compare(now.alphaCutoff, std::clamp<double>(desc.alphaCutoff, 0.0, 1.0), label + ": cutoff");
		}
	}

	TextureAndConstant Tex(const std::string& path, float factor = 1.0f, std::vector<uint32_t> channels = {}) {
		TextureAndConstant t(nullptr, factor, std::move(channels));
		t.sourcePath = path;
		return t;
	}

	// Descriptions shaped like the importers' (glTF, USD, NIF, SARP's bridges).
	std::vector<std::pair<std::string, MaterialDescription>> Corpus() {
		std::vector<std::pair<std::string, MaterialDescription>> v;
		{
			MaterialDescription d;
			d.name = "plastic";
			d.diffuseColor = { 0.5f, 0.3f, 0.2f, 1.0f };
			d.metallic.factor = 0.0f;
			d.roughness.factor = 0.4f;
			v.emplace_back("glTF constant dielectric", d);
		}
		{
			MaterialDescription d;
			d.name = "helmet";
			d.baseColor = Tex("albedo.png");
			d.metallic = Tex("orm.png", 1.0f, { 2u });
			d.roughness = Tex("orm.png", 1.0f, { 1u });
			d.aoMap = Tex("orm.png", 0.8f, { 0u });
			d.normal = Tex("normal.png", 0.75f);
			d.emissive = Tex("emissive.png", 2.0f);
			d.emissiveColor = { 1.0f, 0.5f, 0.25f, 1.0f };
			v.emplace_back("glTF textured metal-rough", d);
			d.name = "cobbles";
			d.heightMap = Tex("height.png");
			d.heightMapScale = 0.04f;
			d.uvTransform.scale = { 2.0f, 2.0f };
			d.uvTransform.rotation = 0.3f;
			v.emplace_back("parallax height map", d);
			d.name = "rock";
			d.heightMap = Tex("rock_atlas_height.dds");
			d.heightMap.uvSetIndex = 1;
			d.heightMap.uvSetName = "__object_reyes_atlas_height";
			d.objectSurfaceSamplingMode = ObjectSurfaceSamplingMode::AtlasBakedHeight;
			d.enableGeometricDisplacement = true;
			d.geometricDisplacementOptIn = true;
			d.geometricDisplacementMin = -0.5f;
			d.geometricDisplacementMax = 0.5f;
			v.emplace_back("object Reyes atlas displacement (UV set 1, untransformed)", d);
			// Object triplanar (stage 4d): every texel is a constant per file, so the blend of nine taps is that texel.
			d.name = "rock triplanar";
			d.objectSurfaceSamplingMode = ObjectSurfaceSamplingMode::TriplanarStochastic;
			d.objectSurfaceTexelDensity = 0.5f;
			v.emplace_back("object triplanar textured", d);
			// A triplanar Reyes material: the projection flags with the atlas mode, so the atlas displacement binds as in stage 4c.
			d.objectSurfaceUseTriplanarProjection = true;
			d.objectSurfaceUseTripleTapStochastic = true;
			d.objectSurfaceSamplingMode = ObjectSurfaceSamplingMode::AtlasBakedHeight;
			v.emplace_back("object triplanar with Reyes atlas displacement", d);
		}
		{
			MaterialDescription d;
			d.name = "bark";
			d.baseColor = Tex("bark.png");
			d.heightMapFromBaseColorAlpha = true;
			d.blendState = BlendState::BLEND_STATE_MASK;
			d.alphaCutoff = 0.4f;
			v.emplace_back("parallax from base alpha, masked", d);
		}
		{
			MaterialDescription d;
			d.name = "leaves";
			d.baseColor = Tex("leaf.png");
			d.blendState = BlendState::BLEND_STATE_MASK;
			d.alphaCutoff = 0.3f;
			d.forceDoubleSided = true;
			d.uvTransform.offset = { 0.25f, -0.5f };
			d.uvTransform.scale = { 2.0f, 3.0f };
			d.uvTransform.rotation = 0.3f;
			v.emplace_back("glTF masked with a UV transform", d);
		}
		{
			MaterialDescription d;
			d.name = "glass";
			d.diffuseColor = { 0.9f, 0.95f, 1.0f, 1.0f };
			d.opacity.factor = 0.4f;
			d.roughness.factor = 0.05f;
			v.emplace_back("glTF blend by opacity factor", d);
		}
		{
			MaterialDescription d;
			d.name = "skyrim armor";
			d.sourceFamily = MaterialSourceFamily::Nif;
			d.baseColor = Tex("armor_d.dds");
			d.normal = Tex("armor_n.dds");
			d.normal.channels = { 0u, 1u, 2u };
			d.resolvedSpecularF0 = { 0.08f, 0.06f, 0.05f };
			d.roughness.factor = 0.6f;
			d.brniflyModelSpaceNormals = true;
			v.emplace_back("NIF model-space normals, RGB F0", d);
		}
		{
			MaterialDescription d;
			d.name = "usd surface";
			d.sourceFamily = MaterialSourceFamily::Usd;
			d.baseColor = Tex("diffuse.png");
			d.baseColor.channels = { 0u, 1u, 2u, 3u };
			d.opacity = Tex("opacity.png");
			d.opacity.channels = { 0u };
			d.alphaCutoff = 0.5f;
			d.normal = Tex("bc5.png");
			d.normal.channels = { 0u, 1u, 4u };
			d.invertNormalGreen = true;
			v.emplace_back("USD masked, opacity texture, two-channel normals", d);
		}
		{
			MaterialDescription d;
			d.name = "car paint";
			d.materialModel = MaterialModel::OpenPBR;
			d.openPBR.baseColor = { 0.6f, 0.05f, 0.04f };
			d.openPBR.baseWeight = 0.9f;
			d.openPBR.baseMetalness = 0.3f;
			d.openPBR.specularRoughness = 0.35f;
			d.openPBR.specularWeight = 0.8f;
			d.openPBR.specularIor = 1.7f;
			d.openPBR.specularColor = { 1.0f, 0.9f, 0.8f };
			d.openPBR.baseDiffuseRoughness = 0.2f;
			d.openPBR.coatWeight = 0.7f;
			d.openPBR.coatColor = { 0.9f, 0.95f, 1.0f };
			d.openPBR.coatRoughness = 0.1f;
			d.openPBR.coatIor = 1.5f;
			d.openPBRTextures.coatRoughness = Tex("coat_rough.png", 1.0f, { 1u });
			d.glintEnabled = true;
			d.glint.density = 5.0e5f;
			v.emplace_back("OpenPBR coat and glints", d);
		}
		{
			MaterialDescription d;
			d.name = "velvet";
			d.materialModel = MaterialModel::OpenPBR;
			d.openPBR.baseColor = { 0.2f, 0.1f, 0.3f };
			d.openPBR.fuzzWeight = 0.8f;
			d.openPBR.fuzzColor = { 1.2f, 0.7f, 0.9f };
			d.openPBR.fuzzRoughness = 0.6f;
			d.openPBRTextures.fuzzColor = Tex("sheen.png");
			d.openPBRTextures.fuzzRoughness = Tex("sheen.png", 1.0f, { 3u });
			d.openPBR.coatWeight = 0.5f;
			d.openPBRTextures.coatColor = Tex("coat_tint.png");
			d.openPBR.emissionLuminance = 3.0f;
			d.openPBR.emissionColor = { 1.0f, 0.8f, 0.6f };
			d.baseColor = Tex("velvet.png");
			v.emplace_back("OpenPBR fuzz over coat, luminance emission", d);
		}
		{
			MaterialDescription d;
			d.name = "unknown kind";
			d.extensionKind.name = "nobody_registered_this";
			v.emplace_back("unknown extension kind (renders as its base)", d);
		}
		{
			// Registered kinds (stage 4e): the example module's EXTERNAL_DIFFUSE, as the kinds scene's glTF spheres carry it.
			MaterialDescription d;
			d.name = "kind clay";
			d.diffuseColor = { 0.8f, 0.5f, 0.3f, 1.0f };
			d.roughness.factor = 0.7f;
			d.extensionKind = MaterialExtensionKind{ "EXTERNAL_DIFFUSE", { 1.0f } };
			v.emplace_back("registered kind, one parameter (tint from the defaults)", d);
			d.name = "kind tinted";
			d.extensionKind.parameters = { 0.3f, 0.4f, 1.0f, 1.0f };
			v.emplace_back("registered kind, four parameters", d);
			d.name = "kind out of range";
			d.extensionKind.parameters = { 1.7f, 0.4f, 1.3f, 2.0f, 9.0f };
			v.emplace_back("registered kind, out of range and a fifth parameter", d);
			d.name = "kind none";
			d.extensionKind.parameters = {};
			v.emplace_back("registered kind, no parameters", d);
			d.name = "kind textured";
			d.extensionKind.parameters = { 0.6f, 0.9f, 0.8f, 0.7f };
			d.baseColor = Tex("clay.png");
			d.normal = Tex("clay_n.png", 0.5f);
			d.metallic = Tex("orm.png", 0.4f, { 2u });
			d.emissive = Tex("glow.png", 1.5f);
			d.emissiveColor = { 0.5f, 0.25f, 0.125f, 1.0f };
			d.blendState = BlendState::BLEND_STATE_MASK;
			d.alphaCutoff = 0.25f;
			v.emplace_back("registered kind, textured, masked, emissive", d);
		}
		{
			MaterialDescription d;
			d.name = "kind layered";
			d.materialModel = MaterialModel::OpenPBR;
			d.openPBR.baseColor = { 0.3f, 0.6f, 0.2f };
			d.openPBR.baseDiffuseRoughness = 0.4f;
			d.openPBR.specularRoughness = 0.3f;
			d.openPBR.coatWeight = 0.6f;
			d.openPBR.coatColor = { 0.9f, 0.8f, 1.0f };
			d.openPBR.coatRoughness = 0.2f;
			d.openPBR.fuzzWeight = 0.5f;
			d.openPBR.fuzzColor = { 0.7f, 0.7f, 0.9f };
			d.extensionKind = MaterialExtensionKind{ "EXTERNAL_DIFFUSE", { 0.25f, 0.5f, 0.75f, 1.0f } };
			v.emplace_back("registered kind under a coat and a fuzz", d);
		}
		{
			MaterialDescription d;
			d.name = "two sets";
			d.baseColor = Tex("albedo.png");
			d.aoMap = Tex("lightmap.png");
			d.aoMap.uvSetIndex = 1;
			v.emplace_back("second UV set occlusion", d);
		}
		return v;
	}

	// Random descriptions over the features the converter reads.
	MaterialDescription Random(std::mt19937& rng, uint32_t index) {
		std::uniform_real_distribution<float> unit(0.0f, 1.0f);
		const auto chance = [&](float p) { return unit(rng) < p; };
		const auto color = [&] { return DirectX::XMFLOAT3{ unit(rng), unit(rng), unit(rng) }; };
		static const char* files[] = { "a.png", "b.png", "c.dds", "d.dds", "e.png" };
		const auto file = [&] { return std::string(files[rng() % 5]); };
		const auto channels = [&](size_t n) {
			std::vector<uint32_t> c;
			if (chance(0.5f)) {
				for (size_t i = 0; i < n; ++i) {
					c.push_back(rng() % 4);
				}
			}
			return c;
		};
		MaterialDescription d;
		d.name = "random " + std::to_string(index);
		d.materialModel = chance(0.5f) ? MaterialModel::OpenPBR : MaterialModel::LegacyPreviewSurface;
		d.diffuseColor = { unit(rng), unit(rng), unit(rng), chance(0.8f) ? 1.0f : unit(rng) };
		d.metallic.factor = unit(rng);
		d.roughness.factor = unit(rng);
		d.resolvedSpecularF0 = chance(0.5f) ? DirectX::XMFLOAT3{ 0.04f, 0.04f, 0.04f } : DirectX::XMFLOAT3{ 0.1f * unit(rng), 0.1f * unit(rng), 0.1f * unit(rng) };
		if (chance(0.6f)) {
			d.baseColor = Tex(file(), 0.5f + unit(rng), chance(0.3f) ? std::vector<uint32_t>{ 0u, 1u, 2u, 3u } : channels(3));
		}
		if (chance(0.5f)) {
			d.metallic = Tex(file(), unit(rng), channels(1));
		}
		if (chance(0.5f)) {
			d.roughness = Tex(file(), unit(rng), channels(1));
		}
		if (chance(0.3f)) {
			d.emissive = Tex(file(), chance(0.8f) ? 2.0f * unit(rng) : 0.0f, channels(3));
		}
		if (chance(0.3f)) {
			d.emissiveColor = { 3.0f * unit(rng), unit(rng), unit(rng), 1.0f };
		}
		if (chance(0.3f)) {
			d.aoMap = Tex(file(), unit(rng), channels(1));
		}
		if (chance(0.5f)) {
			d.normal = Tex(file(), 2.0f * unit(rng), chance(0.3f) ? std::vector<uint32_t>{ 0u, 1u, 4u } : channels(3));
			d.invertNormalGreen = chance(0.3f);
			d.negateNormals = chance(0.1f);
			d.brniflyModelSpaceNormals = chance(0.2f);
		}
		if (chance(0.2f)) {
			d.opacity = Tex(file(), 1.0f, channels(1));
		} else if (chance(0.2f)) {
			d.opacity.factor = unit(rng);
		}
		if (chance(0.2f)) {
			d.blendState = chance(0.5f) ? BlendState::BLEND_STATE_MASK : BlendState::BLEND_STATE_BLEND;
		}
		d.alphaCutoff = unit(rng);
		d.forceDoubleSided = chance(0.2f);
		if (chance(0.3f)) {
			d.uvTransform.offset = { unit(rng) - 0.5f, unit(rng) - 0.5f };
			d.uvTransform.scale = { 0.5f + unit(rng), 0.5f + unit(rng) };
			d.uvTransform.rotation = 6.0f * unit(rng);
		}
		d.glintEnabled = chance(0.1f);
		OpenPBRMaterialParameters& o = d.openPBR;
		o.baseWeight = unit(rng);
		o.baseColor = color();
		o.baseMetalness = unit(rng);
		o.baseDiffuseRoughness = unit(rng);
		o.specularWeight = unit(rng);
		o.specularColor = chance(0.5f) ? DirectX::XMFLOAT3{ 1.0f, 1.0f, 1.0f } : color();
		o.specularRoughness = unit(rng);
		o.specularIor = 1.0f + unit(rng);
		if (chance(0.3f)) {
			o.emissionLuminance = 5.0f * unit(rng);
			o.emissionColor = color();
		}
		if (chance(0.3f)) {
			o.coatWeight = unit(rng);
			o.coatColor = color();
			o.coatRoughness = unit(rng);
			o.coatIor = 1.2f + unit(rng);
		}
		if (chance(0.2f)) {
			d.openPBRTextures.coatColor = Tex(file(), 1.0f, channels(3));
		}
		if (chance(0.1f)) {
			d.openPBRTextures.coatWeight = Tex(file(), 1.0f, channels(1));
		}
		if (chance(0.3f)) {
			o.fuzzWeight = unit(rng);
			o.fuzzColor = { 1.5f * unit(rng), unit(rng), unit(rng) };
			o.fuzzRoughness = unit(rng);
		}
		if (chance(0.1f)) {
			d.openPBRTextures.fuzzRoughness = Tex(file(), 1.0f, channels(1));
		}
		o.geometryOpacity = chance(0.8f) ? 1.0f : unit(rng);
		return d;
	}

	// The renderer's oneTBB executor for the materials module's ParallelFor (BrMaterialsExecutor.h): the tables it uploads are the
	// default threads', byte for byte, and an exception and a nested loop behave the same.
	void TestParallelForExecutor() {
		const auto tables = [] {
			const std::vector<std::array<float, 2>> texels = org::materials::slab::ThinMediumTexelsFrom(org::materials::slab::BakedThinMediumBits());
			const org::materials::slab::ThinMediumTable walked = org::materials::slab::ThinMediumTable::Build(3, 4, 4, 500, 7);
			std::vector<float> all;
			for (const auto& t : texels) all.insert(all.end(), t.begin(), t.end());
			all.insert(all.end(), walked.reflected.begin(), walked.reflected.end());
			all.insert(all.end(), walked.transmitted.begin(), walked.transmitted.end());
			return all;
		};
		const org::materials::slab::ParallelForExecutor before = org::materials::slab::GetParallelForExecutor();
		org::materials::slab::SetParallelForExecutor(nullptr);
		const std::vector<float> expected = tables();
		br::render::InstallBrMaterialsExecutor();
		Require(org::materials::slab::GetParallelForExecutor() == &br::render::BrMaterialsParallelFor, "the renderer's executor is set");
		const std::vector<float> got = tables();
		Require(got.size() == expected.size() && std::memcmp(got.data(), expected.data(), got.size() * sizeof(float)) == 0,
			"the oneTBB executor's tables are the default threads'");
		std::string thrown;
		try {
			org::materials::slab::ParallelFor(64, [](size_t i) {
				if (i % 20 == 7) throw std::runtime_error(std::to_string(i));
			});
		} catch (const std::runtime_error& e) {
			thrown = e.what();
		}
		Require(thrown == "7", "the oneTBB executor rethrows the lowest index's exception");
		std::vector<std::array<int, 33>> nested(16);
		org::materials::slab::ParallelFor(nested.size(), [&](size_t i) { org::materials::slab::ParallelFor(33, [&](size_t j) { nested[i][j] += 1; }); });
		for (const auto& row : nested) {
			for (const int n : row) Require(n == 1, "a nested loop on the oneTBB executor runs every index once");
		}
		org::materials::slab::SetParallelForExecutor(before);
	}

	// OpenPBR's transmission thickness (D235) reaches the library's argument for a thick transmission only; none is none.
	void TestTransmissionThickness() {
		MaterialDescription d;
		d.name = "glass";
		d.materialModel = MaterialModel::OpenPBR;
		d.openPBR.transmissionWeight = 1.0f;
		Require(BuildMaterialDescriptionGraph(d).arguments.transmissionThickness == 0.0, "no thickness stated");
		d.openPBR.transmissionThickness = 0.25f;
		const MaterialDescriptionGraph thick = BuildMaterialDescriptionGraph(d);
		Require(thick.arguments.transmission && thick.arguments.transmissionThickness == 0.25, "the thickness of a thick transmission");
		d.openPBR.geometryThinWalled = true;
		Require(BuildMaterialDescriptionGraph(d).arguments.transmissionThickness == 0.0, "a thin wall has no thickness");
	}

	void TestGaps() {
		// Parallax is covered (stage 4b), Reyes displacement too (stage 4c).
		MaterialDescription height;
		height.heightMap = Tex("height.png");
		height.heightMap.uvSetIndex = 1;
		height.heightMapScale = 0.03f;
		const MaterialDescriptionGraph h = BuildMaterialDescriptionGraph(height);
		Require(h.Covered(), "a parallax height map is covered");
		Require(h.arguments.heightTexture.file == "height.png" && h.arguments.heightTexture.channels[0] == 0 && h.arguments.heightTexture.uvSet == 1 &&
					std::abs(h.arguments.heightScale - 0.03) < 1e-7 && h.arguments.parallaxScaleInput == br::materials::kParallaxScaleInput &&
					h.arguments.parallaxStepsInput == br::materials::kParallaxFadeInput,
			"the height slot of a height map");
		MaterialDescription alphaHeight;
		alphaHeight.baseColor = Tex("albedo.png");
		alphaHeight.heightMap = Tex("ignored.png"); // base alpha wins, as in the fixed path
		alphaHeight.heightMapFromBaseColorAlpha = true;
		const MaterialDescriptionGraph ah = BuildMaterialDescriptionGraph(alphaHeight);
		Require(ah.Covered() && ah.arguments.heightTexture.file == "albedo.png" && ah.arguments.heightTexture.channels[0] == 3,
			"height from base alpha is covered and reads the base colour's alpha");
		MaterialDescription reyes = height;
		reyes.heightMap.uvSetIndex = 0;
		reyes.heightMap.uvSetName = "__object_reyes_atlas_height";
		reyes.objectSurfaceSamplingMode = ObjectSurfaceSamplingMode::AtlasBakedHeight;
		reyes.enableGeometricDisplacement = true;
		reyes.geometricDisplacementOptIn = true;
		reyes.geometricDisplacementMin = -0.25f;
		reyes.geometricDisplacementMax = 0.75f;
		Require(SupportsObjectReyesGeometricDisplacement(reyes), "the Reyes description takes Reyes");
		const MaterialDescriptionGraph r = BuildMaterialDescriptionGraph(reyes);
		Require(r.Covered() && r.arguments.heightTexture.file == "height.png" && r.arguments.heightTexture.uvSet == 0 && r.arguments.displacement &&
					r.arguments.heightUntransformed && r.arguments.displacementMin == -0.25 && r.arguments.displacementMax == 0.75 &&
					r.arguments.parallaxScaleInput.empty() && r.graph.outputs.displacement.Valid(),
			"Reyes displacement is covered: the displacement output from the atlas, untransformed (stage 4c)");
		// Object triplanar is covered (stage 4d): the fixed body's slots read by orgm_object_triplanar, no parallax, coat and fuzz
		// textures unbound, a tangent-space normal's green sign raw, the opacity slot's channel; glints keep the footprint gap.
		MaterialDescription triplanar;
		triplanar.objectSurfaceSamplingMode = ObjectSurfaceSamplingMode::TriplanarStochastic;
		triplanar.objectSurfaceTexelDensity = 0.25f;
		triplanar.materialModel = MaterialModel::OpenPBR;
		triplanar.baseColor = Tex("albedo.png");
		triplanar.normal = Tex("normal.png");
		triplanar.invertNormalGreen = true;
		triplanar.heightMap = Tex("height.png");
		triplanar.opacity = Tex("mask.png", 1.0f, { 0u });
		triplanar.blendState = BlendState::BLEND_STATE_MASK;
		triplanar.openPBRTextures.coatColor = Tex("coat.png");
		const MaterialDescriptionGraph t = BuildMaterialDescriptionGraph(triplanar);
		Require(t.Covered() && t.arguments.objectTriplanar && std::abs(t.arguments.objectTexelDensity - 0.25) < 1e-7, "object triplanar is covered");
		Require(!t.arguments.heightTexture.Present() && t.arguments.parallaxScaleInput.empty() && t.textures.count("height.png") == 0,
			"object triplanar has no parallax");
		Require(t.arguments.coat && !t.arguments.coatColorTexture.Present() && t.textures.count("coat.png") == 0, "object triplanar binds no coat texture");
		Require(t.arguments.normal.invertGreen && t.arguments.opacityTexture.channels[0] == 0, "object triplanar: the raw green sign, the opacity slot's channel");
		const org::materials::graph::CompileResult tc = org::materials::graph::CompileMaterial(t.graph, Host(), Options());
		Require(tc.Ok(), "object triplanar compiles");
		const org::materials::graph::GeneratedProgram th = org::materials::graph::GenerateProgramHlsl(*tc.program, Host());
		Require(th.ok && th.source.find("[branch] if") != std::string::npos, "object triplanar's taps are lazy branches");
		// An opacity map is compressed to its red channel: a slot that names no channel reads that one, one that names a channel reads it.
		MaterialDescription cutOut;
		cutOut.opacity = Tex("mask.png");
		cutOut.opacity.channels.clear();
		cutOut.blendState = BlendState::BLEND_STATE_MASK;
		Require(BuildMaterialDescriptionGraph(cutOut).arguments.opacityTexture.channels[0] == 0, "an opacity slot without a channel reads red");
		cutOut.opacity.channels = { 3u };
		Require(BuildMaterialDescriptionGraph(cutOut).arguments.opacityTexture.channels[0] == 3, "an opacity slot reads the channel it names");
		MaterialDescription glintTriplanar;
		glintTriplanar.objectSurfaceSamplingMode = ObjectSurfaceSamplingMode::TriplanarStochastic;
		glintTriplanar.glintEnabled = true;
		const MaterialDescriptionGraph gt = BuildMaterialDescriptionGraph(glintTriplanar);
		Require(gt.Covered(), "object triplanar glints are covered (stage 4g)");
		const org::materials::graph::CompileResult gtc = org::materials::graph::CompileMaterial(gt.graph, Host(), Options());
		Require(gtc.Ok(), "object triplanar glints compile");
		const org::materials::graph::GeneratedProgram gth = org::materials::graph::GenerateProgramHlsl(*gtc.program, Host());
		Require(gth.ok && gth.source.find("MATERIALS_CLOSURE_GLINT_COORD") != std::string::npos && gth.source.find(".glintGrad = float4(0.0f.xx") == std::string::npos,
			"object triplanar glints carry a coordinate with derivatives");
		MaterialDescription glintTransformed;
		glintTransformed.glintEnabled = true;
		glintTransformed.baseColor = Tex("base.png");
		glintTransformed.baseColor.uvSetIndex = 1u;
		glintTransformed.uvTransform.scale = { 2.0f, 3.0f };
		const MaterialDescriptionGraph gu = BuildMaterialDescriptionGraph(glintTransformed);
		Require(gu.Covered(), "glints on a transformed UV set 1 are covered (stage 4g)");
		const org::materials::graph::CompileResult guc = org::materials::graph::CompileMaterial(gu.graph, Host(), Options());
		Require(guc.Ok(), "glints on a transformed UV set 1 compile");
		const org::materials::graph::GeneratedProgram guh = org::materials::graph::GenerateProgramHlsl(*guc.program, Host());
		Require(guh.ok && guh.source.find("MATERIALS_CLOSURE_GLINT_COORD") != std::string::npos && guh.source.find(".glintGrad = float4(0.0f.xx") == std::string::npos,
			"glints on a transformed UV set carry a coordinate with derivatives");
		MaterialDescription extra;
		extra.additionalTextures.push_back({});
		const MaterialDescriptionGraph extraGraph = BuildMaterialDescriptionGraph(extra);
		Require(extraGraph.Covered() && extraGraph.approximations == Approx::AdditionalTexturesIgnored, "additional textures are ignored, counted (stage 14a)");
		MaterialDescription unknown;
		unknown.extensionKind.name = "nobody_registered_this";
		Require(BuildMaterialDescriptionGraph(unknown).Covered(), "an unknown kind is covered (it renders as its base)");
		// Registered kinds are covered (stage 4e) through the schema the example module registers with the kind.
		MaterialDescription kind;
		kind.extensionKind = MaterialExtensionKind{ "EXTERNAL_DIFFUSE", { 0.3f, 0.4f, 1.0f, 1.0f } };
		const MaterialDescriptionGraph k = BuildMaterialDescriptionGraph(kind);
		Require(k.Covered() && k.arguments.kindNode == "orgm_external_diffuse" && k.arguments.kindParameters.size() == 4, "a registered kind is covered");
		const org::materials::graph::CompileResult kc = org::materials::graph::CompileMaterial(k.graph, Host(), Options());
		Require(kc.Ok(), "a registered kind compiles");
		const org::materials::graph::GeneratedProgram kh = org::materials::graph::GenerateProgramHlsl(*kc.program, Host());
		Require(kh.ok && kh.source.find("kClosureRecordComponents") != std::string::npos && kh.source.find(".kind = 16u;") != std::string::npos,
			"a registered kind's program: kind 16 and its record components");
		// Two parameters are sigma and a grey tint to EncodeRecord, which the schema's inputs (sigma, tint) cannot state.
		MaterialDescription grey = kind;
		grey.extensionKind.parameters = { 0.3f, 0.5f };
		const MaterialDescriptionGraph greyGraph = BuildMaterialDescriptionGraph(grey);
		Require(greyGraph.Covered() && greyGraph.approximations == Approx::KindAsBase && greyGraph.arguments.kindNode.empty(),
			"a record the schema cannot state renders as the base (stage 14a)");
		// The kind has no glint inputs.
		MaterialDescription glintKind = kind;
		glintKind.glintEnabled = true;
		Require(BuildMaterialDescriptionGraph(glintKind).approximations == Approx::KindAsBase, "a glint on a kind without glint inputs renders as the base");
		Require(br::materials::DescribeDescriptionGraphGaps(0u).empty(), "no gap names (terrain is a program since OP7.2)");
		Require(br::materials::DescribeDescriptionGraphApproximations(Approx::KindAsBase | Approx::AdditionalTexturesIgnored) == "kind_as_base additional_textures_ignored",
			"approximation names");
		std::printf("[pass] gaps\n");
	}

	// The terrain program (OP7.2): a SarpTerrain description converts to the terrain graph, whatever else it says; its terrain set,
	// sample flags and displacement range are instance values, so every terrain row binds one program; the program is one Slab
	// with a glint, opaque, one-sided, its occlusion and blend.height from the value nodes, and its displacement slice the height
	// node over the range (OP7.3), a displacement case though it reads no UV set.
	void TestTerrain() {
		MaterialDescription terrain;
		terrain.sourceFamily = MaterialSourceFamily::SarpTerrain;
		terrain.roughness.factor = 0.9f;
		terrain.enableGeometricDisplacement = true;
		const MaterialDescriptionGraph a = BuildMaterialDescriptionGraph(terrain, { 3u, br::materials::kTerrainSampleGeometricDisplacement, -0.1f, 0.3f });
		const MaterialDescriptionGraph b = BuildMaterialDescriptionGraph(terrain, { 7u, 0u });
		Require(a.Covered() && a.terrain && b.terrain && a.approximations == 0u, "terrain converts to the terrain graph");
		Require(a.graph.outputs.occlusion.Valid() && a.graph.outputs.blend.size() == 1 && a.graph.outputs.blend[0].name == "height" &&
					a.graph.outputs.displacement.Valid() && !a.graph.outputs.twoSided,
			"the terrain graph's outputs: surface, occlusion, blend.height and displacement; one-sided");
		const org::materials::graph::CompileResult ca = org::materials::graph::CompileMaterial(a.graph, Host(), Options());
		const org::materials::graph::CompileResult cb = org::materials::graph::CompileMaterial(b.graph, Host(), Options());
		Require(ca.Ok() && cb.Ok() && !ca.proxy && ca.program && cb.program, "the terrain program compiles:\n" + org::materials::graph::FormatDiagnostics(ca.diagnostics));
		// The land form (OP9.4): the same document's M_terrain_land, a parameter fold over terrain.layers with the RVT's surface as its
		// default and a sum fold for occlusion; its constants are instance values too, and it is a program of its own.
		{
			const org::materials::graph::MaterialGraph la = br::materials::BuildTerrainMaterialGraph({ 3u, br::materials::kTerrainSampleGeometricDisplacement, -0.1f, 0.3f },
				br::materials::TerrainMaterialForm::Land);
			const org::materials::graph::MaterialGraph lb = br::materials::BuildTerrainMaterialGraph({ 7u, 0u }, br::materials::TerrainMaterialForm::Land);
			const org::materials::graph::CompileResult cla = org::materials::graph::CompileMaterial(la, Host(), Options());
			const org::materials::graph::CompileResult clb = org::materials::graph::CompileMaterial(lb, Host(), Options());
			Require(cla.Ok() && clb.Ok() && !cla.proxy && cla.program && clb.program,
				"the land form compiles:\n" + org::materials::graph::FormatDiagnostics(cla.diagnostics));
			Require(cla.program->hash.value == clb.program->hash.value && cla.instance.block != clb.instance.block,
				"the land form's terrain set and sample flags are instance values");
			Require(cla.program->hash.value != ca.program->hash.value, "the two forms are two programs");
			Require(la.outputs.occlusion.Valid() && la.outputs.blend.size() == 1 && la.outputs.blend[0].name == "height" && la.outputs.displacement.Valid(),
				"the land form's outputs: surface, occlusion, blend.height and displacement");
			const org::materials::graph::GeneratedProgram land = org::materials::graph::GenerateProgramHlsl(*cla.program, Host());
			Require(land.ok && land.source.find("MaterialsFoldMerge") != std::string::npos && land.source.find("TerrainLayerNode(s, ") != std::string::npos &&
						land.source.find("TerrainRvtNode(s, ") != std::string::npos,
				"the land form folds the layer node over the list and reads the RVT node\n" + land.source);
		}
#if defined(TERRAIN_EXAMPLES_DOCUMENT)
		// The terrain examples (TerrainExamples.cs): the graph form with rules and the custom-node form with the same rules load
		// over the terrain module's libraries and compile; the graph form folds, the rules add two slabs to each.
		{
			const auto libraries = ::org::materials::mtlx::Libraries::Load(TERRAIN_MTLX_LIBRARIES, TERRAIN_ORGMLIB_DIR, br::render::BrTerrainMaterialLibraries());
			Require(libraries != nullptr, "the MaterialX libraries and the terrain module's load");
			const ::org::materials::mtlx::LoadResult examples = ::org::materials::mtlx::LoadFile(*libraries, TERRAIN_EXAMPLES_DOCUMENT);
			for (const std::string name : { "M_terrain_land_rules", "M_terrain_custom_rules" }) {
				const ::org::materials::mtlx::LoadedMaterial* example = examples.Find(name);
				Require(example != nullptr, "the terrain example " + name + " loads:\n" + org::materials::graph::FormatDiagnostics(examples.diagnostics));
				const org::materials::graph::CompileResult compiled = org::materials::graph::CompileMaterial(example->graph, Host(), Options());
				Require(compiled.Ok() && compiled.program && !compiled.proxy,
					"the terrain example " + name + " compiles:\n" + org::materials::graph::FormatDiagnostics(compiled.diagnostics));
				const org::materials::graph::GeneratedProgram hlsl = org::materials::graph::GenerateProgramHlsl(*compiled.program, Host());
				const bool land = name == "M_terrain_land_rules";
				Require(hlsl.ok && (hlsl.source.find("MaterialsFoldMerge") != std::string::npos) == land &&
							hlsl.source.find(land ? "TerrainLayerNode(s, " : "TerrainSurfaceNode(s, ") != std::string::npos,
					"the terrain example " + name + "'s nodes");
				Require(compiled.program->surface.closures >= 3, "the terrain example " + name + ": the terrain's surface and the two rules' slabs");
			}
		}
#endif
		Require(ca.program->hash.value == cb.program->hash.value, "the terrain set, sample flags and displacement range are not program identity");
		Require(ca.instance.block != cb.instance.block, "the terrain set and sample flags are instance values");
		const org::materials::graph::SurfaceShape& shape = ca.program->surface;
		Require(shape.closures == 1 && shape.customSurfaces == 1 && shape.glints == 1 && !shape.maySimple, "one Slab with a glint");
		Require(ca.program->alphaMode == org::materials::graph::AlphaMode::Opaque && !ca.program->twoSided && ca.program->coverage.cls == org::materials::graph::CoverageClass::Opaque,
			"the terrain program is opaque and one-sided");
		const org::materials::graph::ProgramSlice* displacement = ca.program->FindSlice("displacement");
		Require(displacement && displacement->present, "the terrain program has a displacement slice");
		const org::materials::graph::GeneratedProgram hlsl = org::materials::graph::GenerateProgramHlsl(*ca.program, Host());
		const auto count = [&](const std::string& what) {
			size_t n = 0;
			for (size_t at = hlsl.source.find(what); at != std::string::npos; at = hlsl.source.find(what, at + what.size())) ++n;
			return n;
		};
		const auto fn = [](const char* node) { return Host().Find(node)->hlslFunction; };
		Require(hlsl.ok && count("#include \"TerrainHost/terrain_material_nodes.hlsli\"") == 1 &&
					count(fn(br::materials::kTerrainSurfaceNode) + "(s, ") == 1 &&
					count(fn(br::materials::kTerrainOcclusionNode) + "(s, ") >= 1 &&
					count(fn(br::materials::kTerrainHeightNode) + "(s, ") == 2,
			"the terrain program calls the surface node once, the height node in its blend and displacement entries (occlusion also in the occlusion-only entry) and includes their file\n" + hlsl.source);
		{
			// The surface and occlusion nodes share one terrain evaluation per sample (terrain_material_nodes.hlsli), keyed by the
			// position and the terrain set: in the surface entry both calls must pass the same set and flags expressions, or the
			// compiler cannot fold the key and inlines a second evaluation.
			const std::string surfaceCall = fn(br::materials::kTerrainSurfaceNode) + "(s, ";
			const std::string occlusionCall = fn(br::materials::kTerrainOcclusionNode) + "(s, ";
			const size_t s0 = hlsl.source.find(surfaceCall);
			const size_t o0 = s0 == std::string::npos ? std::string::npos : hlsl.source.find(occlusionCall, s0);
			std::string surfaceArgs, occlusionArgs;
			if (s0 != std::string::npos && o0 != std::string::npos) {
				const size_t sa = s0 + surfaceCall.size();
				surfaceArgs = hlsl.source.substr(sa, hlsl.source.rfind(',', hlsl.source.find(';', sa)) - sa); // up to the out argument
				const size_t oa = o0 + occlusionCall.size();
				occlusionArgs = hlsl.source.substr(oa, hlsl.source.rfind(',', hlsl.source.find(';', oa)) - oa);
			}
			Require(!surfaceArgs.empty() && surfaceArgs == occlusionArgs,
				"the terrain surface and occlusion nodes take the same inputs (one shared evaluation)\n" + surfaceArgs + "\n" + occlusionArgs + "\n" + hlsl.source);
		}
		Require(hlsl.source.find("flags &= ~(MATERIALS_CLOSURE_GLINT") == std::string::npos, "the terrain surface keeps its glint");
		std::printf("[pass] terrain\n");
	}

	void TestFiles() {
		MaterialDescription d;
		d.baseColor = Tex("albedo.png");
		d.metallic = Tex("orm.png", 1.0f, { 2u });
		d.roughness = Tex("orm.png", 1.0f, { 1u });
		const MaterialDescriptionGraph g = BuildMaterialDescriptionGraph(d);
		Require(g.textures.size() == 2 && g.textures.count("albedo.png") == 1 && g.textures.count("orm.png") == 1, "one texture entry per file");
		Require(g.arguments.baseColorTexture.colorSpace == org::materials::graph::ColorSpace::SrgbRec709, "base colour defaults to sRGB");
		Require(g.arguments.metalnessTexture.colorSpace == org::materials::graph::ColorSpace::Data && g.arguments.metalnessTexture.channels[0] == 2, "metalness: data, blue");
		std::printf("[pass] files\n");
	}

	void TestCorpusAndSweep() {
		Stats corpus;
		for (const auto& [what, desc] : Corpus()) {
			Check(desc, what, corpus);
		}
		std::printf("[pass] corpus: %u materials, %zu programs, %zu families\n", corpus.materials, corpus.programs.size(), corpus.families.size());
		Stats sweep;
		std::mt19937 rng(20261209u);
		for (uint32_t i = 0; i < 150; ++i) {
			Check(Random(rng, i), "sweep", sweep);
		}
		std::printf("[pass] sweep: %u materials, %u covered, %zu programs, %zu families; coverage classes", sweep.materials, sweep.covered,
			sweep.programs.size(), sweep.families.size());
		for (const auto& [cls, count] : sweep.classes) {
			std::printf(" %s %u", org::materials::graph::CoverageClassName(static_cast<org::materials::graph::CoverageClass>(cls)), count);
		}
		std::printf("\n");
	}

	// OP11.2 (Materials_Overhaul_Plan.md §11.8): a NIF material's description as the Skyrim library's argument block, written
	// and read back as a content cache stores it, builds the same graph as the description's lowering, byte for byte, so its
	// program identity does not move. Over the corpus and a sweep; only terrain, registered kinds and additional textures are
	// refused.
	void TestSkyrim() {
		namespace skyrim = org::materials::skyrim;
		uint32_t equal = 0, refused = 0;
		const auto check = [&](const MaterialDescription& desc, const std::string& what) {
			std::map<std::string, std::shared_ptr<TextureAsset>> textures;
			const auto args = br::materials::SkyrimArgumentsFromDescription(desc, &textures);
			const MaterialDescriptionGraph g = BuildMaterialDescriptionGraph(desc);
			if (!args) {
				Require(desc.sourceFamily == MaterialSourceFamily::SarpTerrain || !desc.extensionKind.name.empty() || !desc.additionalTextures.empty(),
					what + ": refused without a reason");
				++refused;
				return;
			}
			std::string bytes;
			skyrim::WriteSkyrimMaterialArguments(*args, bytes);
			skyrim::SkyrimMaterialArguments stored;
			Require(skyrim::ReadSkyrimMaterialArguments(bytes, stored) && stored == *args, what + ": the block round-trips");
			Require(org::materials::graph::SerializeMaterialGraph(skyrim::BuildSkyrimMaterial(stored)) == org::materials::graph::SerializeMaterialGraph(g.graph),
				what + ": skyrim_default's graph differs from the description's");
			Require(textures.size() == g.textures.size(), what + ": the same texture files");
			// OP11.2b: the block as a graph source (MaterialGraphSourceKind::Skyrim) binds the same graph and files.
			MaterialGraphSource source;
			source.kind = MaterialGraphSourceKind::Skyrim;
			source.skyrim = stored;
			source.textures = textures;
			const MaterialDescriptionGraph bound = br::materials::BuildMaterialGraphSourceGraph(source);
			Require(org::materials::graph::SerializeMaterialGraph(bound.graph) == org::materials::graph::SerializeMaterialGraph(g.graph),
				what + ": the Skyrim source's bound graph differs from the description's");
			Require(bound.textures.size() == g.textures.size(), what + ": the Skyrim source binds the same texture files");
			Require(stored.identity.sourceMaterialIdentity == desc.sourceMaterialIdentity && stored.identity.semanticFamily == desc.semanticFamily,
				what + ": the identity block");
			++equal;
		};
		for (const auto& [what, desc] : Corpus()) {
			check(desc, what);
		}
		std::mt19937 rng(20261220u);
		for (uint32_t i = 0; i < 400; ++i) {
			check(Random(rng, i), "sweep " + std::to_string(i));
		}
		std::printf("[pass] skyrim: %u materials build the description's graph, %u refused\n", equal, refused);
	}

	// --- USD materials through the library (Materials_Overhaul_Plan.md §11.5 OP9.6) ---------------------------------------

	// A UsdShade network of MaterialX nodes (the mtlx render context), the same material as a MaterialX document named by a
	// shader's sourceAsset, a UsdPreviewSurface network of USD's own nodes, and the materials that keep their descriptions.
	constexpr const char* kNetworkNodes = R"(
            def Shader "S"
            {
                uniform token info:id = "ND_open_pbr_surface_surfaceshader"
                color3f inputs:base_color.connect = </W/Net/N_mix.outputs:out>
                float inputs:base_metalness = 0
                float inputs:specular_roughness = 0.35
                float inputs:coat_weight.connect = </W/Net/N_mask.outputs:out>
                float inputs:coat_roughness = 0.05
                token outputs:surface
            }
            def Shader "N_mix"
            {
                uniform token info:id = "ND_mix_color3"
                color3f inputs:bg = (0.8, 0.1, 0.1)
                color3f inputs:fg = (0.9, 0.9, 0.9)
                float inputs:mix.connect = </W/Net/N_mod.outputs:out>
                color3f outputs:out
            }
            def Shader "N_mod"
            {
                uniform token info:id = "ND_modulo_float"
                float inputs:in1.connect = </W/Net/N_floor.outputs:out>
                float inputs:in2 = 2
                float outputs:out
            }
            def Shader "N_floor"
            {
                uniform token info:id = "ND_floor_float"
                float inputs:in.connect = </W/Net/N_u.outputs:out>
                float outputs:out
            }
            def Shader "N_u"
            {
                uniform token info:id = "ND_extract_vector2"
                float2 inputs:in.connect = </W/Net/N_uv.outputs:out>
                int inputs:index = 0
                float outputs:out
            }
            def Shader "N_uv"
            {
                uniform token info:id = "ND_texcoord_vector2"
                int inputs:index = 0
                float2 outputs:out
            }
            def Shader "N_mask"
            {
                uniform token info:id = "ND_geompropvalue_float"
                string inputs:geomprop = "mask"
                float inputs:default = 0
                float outputs:out
            }
)";

	constexpr const char* kNetworkDocument = R"(<?xml version="1.0"?>
<materialx version="1.39">
  <texcoord name="N_uv" type="vector2"><input name="index" type="integer" value="0" /></texcoord>
  <extract name="N_u" type="float"><input name="in" type="vector2" nodename="N_uv" /><input name="index" type="integer" value="0" /></extract>
  <floor name="N_floor" type="float"><input name="in" type="float" nodename="N_u" /></floor>
  <modulo name="N_mod" type="float"><input name="in1" type="float" nodename="N_floor" /><input name="in2" type="float" value="2" /></modulo>
  <mix name="N_mix" type="color3"><input name="bg" type="color3" value="0.8, 0.1, 0.1" /><input name="fg" type="color3" value="0.9, 0.9, 0.9" /><input name="mix" type="float" nodename="N_mod" /></mix>
  <geompropvalue name="N_mask" type="float"><input name="geomprop" type="string" value="mask" /><input name="default" type="float" value="0" /></geompropvalue>
  <open_pbr_surface name="S" type="surfaceshader">
    <input name="base_color" type="color3" nodename="N_mix" />
    <input name="base_metalness" type="float" value="0" />
    <input name="specular_roughness" type="float" value="0.35" />
    <input name="coat_weight" type="float" nodename="N_mask" />
    <input name="coat_roughness" type="float" value="0.05" />
  </open_pbr_surface>
  <surfacematerial name="M" type="material"><input name="surfaceshader" type="surfaceshader" nodename="S" /></surfacematerial>
</materialx>
)";

	void RequireSameProgram(const org::materials::graph::MaterialGraph& a, const org::materials::graph::MaterialGraph& b, const std::string& what) {
		const org::materials::graph::CompileResult ca = org::materials::graph::CompileMaterial(a, Host(), Options());
		const org::materials::graph::CompileResult cb = org::materials::graph::CompileMaterial(b, Host(), Options());
		Require(ca.Ok() && cb.Ok() && ca.program && cb.program, what + ": both compile:\n" + org::materials::graph::FormatDiagnostics(ca.diagnostics) +
			org::materials::graph::FormatDiagnostics(cb.diagnostics));
		Require(ca.program->hash.value == cb.program->hash.value, what + ": program identity");
		Require(ca.instance.block == cb.instance.block && ca.instance.bindings.size() == cb.instance.bindings.size(), what + ": instance block and bindings");
	}

	void TestUsdNetworks() {
#if defined(TERRAIN_EXAMPLES_DOCUMENT)
		const std::filesystem::path dir = std::filesystem::temp_directory_path() / "br_usd_network_tests";
		std::filesystem::create_directories(dir);
		const std::filesystem::path document = dir / "network.mtlx";
		{
			std::ofstream out(document, std::ios::trunc);
			out << kNetworkDocument;
		}
		std::string documentPath = document.generic_string();
		// A BC5 normal map's header: DDS with a DX10 header, DXGI_FORMAT_BC5_UNORM (83), no pixels (only the header is read).
		const std::filesystem::path rgNormal = dir / "rg_normal.dds";
		{
			std::array<std::uint8_t, 148> dds{};
			std::memcpy(dds.data(), "DDS ", 4);
			dds[4] = 124;
			dds[76] = 32;
			dds[80] = 0x4; // DDPF_FOURCC
			std::memcpy(dds.data() + 84, "DX10", 4);
			dds[128] = 83;
			std::ofstream out(rgNormal, std::ios::binary | std::ios::trunc);
			out.write(reinterpret_cast<const char*>(dds.data()), std::streamsize(dds.size()));
		}
		const std::string rgNormalPath = rgNormal.generic_string();
		const std::string usda = std::string(R"(#usda 1.0
def Xform "W"
{
    def Material "Net"
    {
        token outputs:mtlx:surface.connect = </W/Net/S.outputs:surface>
)") + kNetworkNodes + R"(    }
    def Material "Doc"
    {
        token outputs:mtlx:surface.connect = </W/Doc/S.outputs:surface>
        def Shader "S"
        {
            uniform token info:implementationSource = "sourceAsset"
            uniform asset info:mtlx:sourceAsset = @)" + documentPath + R"(@
            uniform token info:mtlx:sourceAsset:subIdentifier = "M"
            token outputs:surface
        }
    }
    def Material "Preview"
    {
        token outputs:surface.connect = </W/Preview/S.outputs:surface>
        def Shader "S"
        {
            uniform token info:id = "UsdPreviewSurface"
            color3f inputs:diffuseColor.connect = </W/Preview/T.outputs:rgb>
            float inputs:opacity.connect = </W/Preview/T.outputs:a>
            float inputs:opacityThreshold = 0.5
            float inputs:roughness = 0.4
            token outputs:surface
        }
        def Shader "T"
        {
            uniform token info:id = "UsdUVTexture"
            asset inputs:file = @albedo.png@
            token inputs:sourceColorSpace = "sRGB"
            token inputs:wrapS = "clamp"
            float4 inputs:scale = (0.5, 0.5, 0.5, 1)
            float2 inputs:st.connect = </W/Preview/X.outputs:result>
            float3 outputs:rgb
            float outputs:a
        }
        def Shader "X"
        {
            uniform token info:id = "UsdTransform2d"
            float2 inputs:in.connect = </W/Preview/P.outputs:result>
            float inputs:rotation = 30
            float2 inputs:scale = (2, 2)
            float2 inputs:translation = (0.1, 0.2)
            float2 outputs:result
        }
        def Shader "P"
        {
            uniform token info:id = "UsdPrimvarReader_float2"
            string inputs:varname = "st"
            float2 outputs:result
        }
    }
    def Material "Rg"
    {
        token outputs:surface.connect = </W/Rg/S.outputs:surface>
        def Shader "S"
        {
            uniform token info:id = "UsdPreviewSurface"
            normal3f inputs:normal.connect = </W/Rg/N.outputs:rgb>
            token outputs:surface
        }
        def Shader "N"
        {
            uniform token info:id = "UsdUVTexture"
            asset inputs:file = @)" + rgNormalPath + R"(@
            token inputs:sourceColorSpace = "raw"
            float4 inputs:scale = (2, 2, 2, 1)
            float4 inputs:bias = (-1, -1, -1, 0)
            float3 outputs:rgb
        }
    }
    def Material "Displaced"
    {
        token outputs:surface.connect = </W/Displaced/S.outputs:surface>
        def Shader "S"
        {
            uniform token info:id = "UsdPreviewSurface"
            float inputs:displacement = 0.1
            token outputs:surface
        }
    }
    def Material "Height"
    {
        token outputs:surface.connect = </W/Height/S.outputs:surface>
        token outputs:displacement.connect = </W/Height/S.outputs:displacement>
        def Shader "S"
        {
            uniform token info:id = "UsdPreviewSurface"
            float inputs:roughness = 0.4
            float inputs:displacement.connect = </W/Height/H.outputs:r>
            token outputs:surface
            token outputs:displacement
        }
        def Shader "H"
        {
            uniform token info:id = "UsdUVTexture"
            asset inputs:file = @height.png@
            token inputs:sourceColorSpace = "raw"
            float4 inputs:scale = (0.25, 1, 1, 1)
            float4 inputs:bias = (-0.1, 0, 0, 0)
            float2 inputs:st.connect = </W/Height/P.outputs:result>
            float outputs:r
        }
        def Shader "P"
        {
            uniform token info:id = "UsdPrimvarReader_float2"
            string inputs:varname = "st"
            float2 outputs:result
        }
    }
    def Material "HeightNode"
    {
        token outputs:surface.connect = </W/HeightNode/S.outputs:surface>
        token outputs:displacement.connect = </W/HeightNode/D.outputs:out>
        def Shader "S"
        {
            uniform token info:id = "UsdPreviewSurface"
            float inputs:roughness = 0.4
            token outputs:surface
            token outputs:displacement
        }
        def Shader "H"
        {
            uniform token info:id = "UsdUVTexture"
            asset inputs:file = @height.png@
            token inputs:sourceColorSpace = "raw"
            float4 inputs:scale = (0.25, 1, 1, 1)
            float4 inputs:bias = (-0.1, 0, 0, 0)
            float2 inputs:st.connect = </W/HeightNode/P.outputs:result>
            float outputs:r
        }
        def Shader "P"
        {
            uniform token info:id = "UsdPrimvarReader_float2"
            string inputs:varname = "st"
            float2 outputs:result
        }
        def Shader "D"
        {
            uniform token info:id = "ND_displacement_float"
            float inputs:displacement.connect = </W/HeightNode/H.outputs:r>
            float inputs:scale = 2
            token outputs:out
        }
    }
    def Material "HeightTexture"
    {
        token outputs:surface.connect = </W/HeightTexture/S.outputs:surface>
        token outputs:displacement.connect = </W/HeightTexture/H.outputs:r>
        def Shader "S"
        {
            uniform token info:id = "UsdPreviewSurface"
            float inputs:roughness = 0.4
            token outputs:surface
            token outputs:displacement
        }
        def Shader "H"
        {
            uniform token info:id = "UsdUVTexture"
            asset inputs:file = @height.png@
            token inputs:sourceColorSpace = "raw"
            float4 inputs:scale = (0.25, 1, 1, 1)
            float4 inputs:bias = (-0.1, 0, 0, 0)
            float2 inputs:st.connect = </W/HeightTexture/P.outputs:result>
            float outputs:r
        }
        def Shader "P"
        {
            uniform token info:id = "UsdPrimvarReader_float2"
            string inputs:varname = "st"
            float2 outputs:result
        }
    }
    def Material "HeightGreen"
    {
        token outputs:surface.connect = </W/HeightGreen/S.outputs:surface>
        def Shader "S"
        {
            uniform token info:id = "UsdPreviewSurface"
            float inputs:roughness = 0.4
            float inputs:displacement.connect = </W/HeightGreen/H.outputs:g>
            token outputs:surface
            token outputs:displacement
        }
        def Shader "H"
        {
            uniform token info:id = "UsdUVTexture"
            asset inputs:file = @height.png@
            token inputs:sourceColorSpace = "raw"
            float4 inputs:scale = (0.25, 1, 1, 1)
            float4 inputs:bias = (-0.1, 0, 0, 0)
            float2 inputs:st.connect = </W/HeightGreen/P.outputs:result>
            float outputs:g
        }
        def Shader "P"
        {
            uniform token info:id = "UsdPrimvarReader_float2"
            string inputs:varname = "st"
            float2 outputs:result
        }
    }
    def Material "Flat"
    {
        token outputs:surface.connect = </W/Flat/S.outputs:surface>
        def Shader "S"
        {
            uniform token info:id = "UsdPreviewSurface"
            float inputs:roughness = 0.4
            token outputs:surface
            token outputs:displacement
        }
        def Shader "H"
        {
            uniform token info:id = "UsdUVTexture"
            asset inputs:file = @height.png@
            token inputs:sourceColorSpace = "raw"
            float4 inputs:scale = (0.25, 1, 1, 1)
            float4 inputs:bias = (-0.1, 0, 0, 0)
            float2 inputs:st.connect = </W/Flat/P.outputs:result>
            float outputs:r
        }
        def Shader "P"
        {
            uniform token info:id = "UsdPrimvarReader_float2"
            string inputs:varname = "st"
            float2 outputs:result
        }
    }
    def Material "Nifly" (
        customData = { string "brnifly:material" = "{}" }
    )
    {
        token outputs:surface.connect = </W/Nifly/S.outputs:surface>
        def Shader "S"
        {
            uniform token info:id = "UsdPreviewSurface"
            token outputs:surface
        }
    }
}
)";
		pxr::UsdStageRefPtr stage = pxr::UsdStage::CreateInMemory();
		Require(stage->GetRootLayer()->ImportFromString(usda), "the test stage parses");
		const auto material = [&](const char* path) { return pxr::UsdShadeMaterial(stage->GetPrimAtPath(pxr::SdfPath(path))); };

		// The network: its graph equals the equivalent document's (program identity, instance block, bindings).
		std::string why;
		const std::optional<MaterialGraphSource> net = USDLoader::ReadMaterialNetwork(material("/W/Net"), &why);
		Require(net && net->kind == MaterialGraphSourceKind::Network && net->shaderNode == 0u, "the mtlx network reads: " + why);
		Require(USDLoader::MaterialNetworkStreams(net->network) == std::vector<std::string>{ "mask" }, "the network reads the stream 'mask'");
		MaterialGraphSource netSource = *net;
		netSource.row = std::make_shared<const MaterialDescription>();
		const MaterialDescriptionGraph netGraph = br::materials::BuildMaterialGraphSourceGraph(netSource);
		Require(netGraph.error.empty(), "the network builds: " + netGraph.error);

		// The document named by the sourceAsset: loaded through the materials module's loader, equal to the network.
		const std::optional<MaterialGraphSource> doc = USDLoader::ReadMaterialNetwork(material("/W/Doc"), &why);
		Require(doc && doc->kind == MaterialGraphSourceKind::Document && doc->documentMaterial == "M", "the sourceAsset reads as a document: " + why);
		MaterialGraphSource docSource = *doc;
		docSource.row = netSource.row;
		const MaterialDescriptionGraph docGraph = br::materials::BuildMaterialGraphSourceGraph(docSource);
		Require(docGraph.error.empty(), "the document loads: " + docGraph.error);
		RequireSameProgram(netGraph.graph, docGraph.graph, "network against its document");

		// UsdPreviewSurface with USD's own nodes: an sRGB image through a UsdTransform2d, its alpha as a cutout.
		const std::optional<MaterialGraphSource> preview = USDLoader::ReadMaterialNetwork(material("/W/Preview"), &why);
		Require(preview && preview->kind == MaterialGraphSourceKind::Network, "the UsdPreviewSurface network reads: " + why);
		const std::vector<USDLoader::MaterialNetworkImage> images = USDLoader::MaterialNetworkImages(preview->network);
		Require(images.size() == 1u && images[0].file == "albedo.png" && images[0].srgb, "the preview reads albedo.png as sRGB");
		Require(!images[0].redOnly && images[0].alphaCoverageReference == 128u, "the preview's cut-out tests albedo.png's alpha at its threshold, 0.5");
		MaterialGraphSource previewSource = *preview;
		// Its primvar reader of "st" is the mesh's texture set, not a named stream.
		USDLoader::BindNetworkUvSets(previewSource.network, { "st" });
		Require(USDLoader::MaterialNetworkStreams(previewSource.network).empty() &&
					std::any_of(previewSource.network.nodes.begin(), previewSource.network.nodes.end(),
						[](const org::materials::graph::ProceduralNode& n) { return n.nodedef == "ND_texcoord_vector2"; }),
			"the preview reads st as texture set 0");
		previewSource.row = netSource.row;
		const MaterialDescriptionGraph previewGraph = br::materials::BuildMaterialGraphSourceGraph(previewSource);
		Require(previewGraph.error.empty() && previewGraph.graph.outputs.alphaMode == org::materials::graph::AlphaMode::Mask, "the preview builds a cutout: " + previewGraph.error);
		const org::materials::graph::CompileResult pc = org::materials::graph::CompileMaterial(previewGraph.graph, Host(), Options());
		Require(pc.Ok() && pc.program, "the preview compiles:\n" + org::materials::graph::FormatDiagnostics(pc.diagnostics));
		// UsdTransform2d acts on st as USD states it: texcoord is st (the host's (u, 1 - v) of the stored (s, 1 - t)), so
		// st' = R(30 degrees, counterclockwise) (2 st) + (0.1, 0.2), and the image reads st' at D3D's (s', 1 - t').
		{
			org::materials::graph::ReferenceInputs in = NewInputs();
			std::array<double, 2> read{ -1.0, -1.0 };
			in.sample.values["uv0"] = org::materials::graph::Value::Vector2(0.3, 0.1); // inside the clamp after the transform
			in.texels = [&read](const org::materials::graph::TextureQuery& q) -> std::optional<std::array<double, 4>> {
				read = q.uv;
				return std::array<double, 4>{ 0.5, 0.5, 0.5, 1.0 };
			};
			const org::materials::graph::LinkResult link = org::materials::graph::Link(previewGraph.graph, Host());
			org::materials::graph::MaterialReference reference(previewGraph.graph, link, in, &org::materials::slab::BakedSlabTables());
			const org::materials::graph::ReferenceMaterial m = reference.EvaluateMaterial();
			Require(!org::materials::graph::HasErrors(m.diagnostics), "the preview evaluates:\n" + org::materials::graph::FormatDiagnostics(m.diagnostics));
			const double s0 = 0.3, t0 = 0.1, c = std::cos(30.0 * 3.14159265358979323846 / 180.0), sn = std::sin(30.0 * 3.14159265358979323846 / 180.0);
			const double s1 = c * 2.0 * s0 - sn * 2.0 * t0 + 0.1, t1 = sn * 2.0 * s0 + c * 2.0 * t0 + 0.2;
			Compare(read[0], s1, "UsdTransform2d's s");
			Compare(read[1], 1.0 - t1, "UsdTransform2d's t (D3D)");
		}

		// A surface's lengths (orgm_transmission_thickness, transmission_depth, subsurface_radius) are in the stage's units: a value
		// and a link in metres, as the points are stored; a stage in metres adds no node; the other inputs keep their values.
		for (const double metres : { 0.01, 1.0 }) {
			const pxr::UsdStageRefPtr lengths = pxr::UsdStage::CreateInMemory();
			Require(lengths->GetRootLayer()->ImportFromString("#usda 1.0\n(\n    metersPerUnit = " + std::to_string(metres) + "\n)\n" + R"(
def Material "Value"
{
    token outputs:mtlx:surface.connect = </Value/S.outputs:surface>
    def Shader "S"
    {
        uniform token info:id = "ND_open_pbr_surface_surfaceshader"
        float inputs:transmission_weight = 1
        float inputs:orgm_transmission_thickness = 40
        float inputs:transmission_depth = 20
        float inputs:subsurface_weight = 1
        token outputs:surface
    }
}
def Material "Link"
{
    token outputs:mtlx:surface.connect = </Link/S.outputs:surface>
    def Shader "S"
    {
        uniform token info:id = "ND_open_pbr_surface_surfaceshader"
        float inputs:transmission_weight = 1
        float inputs:orgm_transmission_thickness.connect = </Link/C.outputs:out>
        token outputs:surface
    }
    def Shader "C"
    {
        uniform token info:id = "ND_constant_float"
        float inputs:value = 40
        float outputs:out
    }
}
)"), "the length stage parses");
			using Input = org::materials::graph::ProceduralInput;
			const auto inputOf = [](const org::materials::graph::ProceduralNode& node, std::string_view name) {
				const auto in = std::find_if(node.inputs.begin(), node.inputs.end(), [&](const Input& i) { return i.name == name; });
				Require(in != node.inputs.end(), "the node has no input " + std::string(name));
				return *in;
			};
			const auto read = [&](const char* path) {
				const auto source = USDLoader::ReadMaterialNetwork(pxr::UsdShadeMaterial(lengths->GetPrimAtPath(pxr::SdfPath(path))), &why);
				Require(source && source->kind == MaterialGraphSourceKind::Network, std::string("a transmission thickness reads: ") + why);
				return source->network;
			};
			const auto valued = read("/Value");
			const Input thickness = inputOf(valued.nodes[0], "orgm_transmission_thickness");
			Require(thickness.value.size() == 1u && std::abs(thickness.value[0] - 40.0 * metres) < 1.0e-9, "a thickness is in metres");
			Require(std::abs(inputOf(valued.nodes[0], "transmission_depth").value[0] - 20.0 * metres) < 1.0e-9, "a depth is in metres");
			const auto radius = std::ranges::count_if(valued.nodes[0].inputs, [](const Input& i) { return i.name == "subsurface_radius"; });
			Require(radius == (metres == 1.0 ? 0 : 1), "an unauthored radius is said where the stage's unit is not a metre");
			if (radius) Require(std::abs(inputOf(valued.nodes[0], "subsurface_radius").value[0] - metres) < 1.0e-9, "the radius's default is one unit");
			Require(inputOf(valued.nodes[0], "transmission_weight").value == std::vector<double>{ 1.0 }, "a weight is not a length");
			const auto linked = read("/Link");
			const Input link = inputOf(linked.nodes[0], "orgm_transmission_thickness");
			Require(link.node > 0, "a linked thickness stays a link");
			const auto& producer = linked.nodes[static_cast<size_t>(link.node)];
			if (metres == 1.0) {
				Require(producer.nodedef == "ND_constant_float", "a thickness in metres is not scaled");
			} else {
				Require(producer.nodedef == "ND_multiply_float" && inputOf(producer, "in1").node > 0 &&
							std::abs(inputOf(producer, "in2").value[0] - metres) < 1.0e-9,
					"a linked thickness is scaled to metres");
			}
		}

		// A two-channel normal: blue is reconstructed from red and green before the scale and bias.
		{
			const std::optional<MaterialGraphSource> rg = USDLoader::ReadMaterialNetwork(material("/W/Rg"), &why);
			Require(rg && rg->kind == MaterialGraphSourceKind::Network, "the two-channel normal network reads: " + why);
			Require(std::any_of(rg->network.nodes.begin(), rg->network.nodes.end(), [](const org::materials::graph::ProceduralNode& n) { return n.name == "N_rgz"; }),
				"a BC5 normal's blue is reconstructed");
			MaterialGraphSource rgSource = *rg;
			rgSource.row = netSource.row;
			const MaterialDescriptionGraph rgGraph = br::materials::BuildMaterialGraphSourceGraph(rgSource);
			Require(rgGraph.error.empty(), "the two-channel normal builds: " + rgGraph.error);
			Require(org::materials::graph::CompileMaterial(rgGraph.graph, Host(), Options()).Ok(), "the two-channel normal compiles");
		}
		// The colour space rule's headers: 8-bit RGB is sRGB, 8-bit grey raw, 16-bit raw, a gAMA of 1 raw, an sRGB chunk
		// sRGB whatever the depth.
		{
			const auto png = [](uint8_t depth, uint8_t type, const char* chunk, uint32_t value) {
				std::vector<std::uint8_t> b = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R', 0, 0, 0, 4, 0, 0, 0, 4, depth, type, 0, 0, 0, 0, 0, 0, 0 };
				if (chunk) {
					const uint32_t length = std::string_view(chunk) == "gAMA" ? 4u : 1u;
					for (int i = 3; i >= 0; --i) b.push_back(std::uint8_t(length >> (8 * i)));
					b.insert(b.end(), chunk, chunk + 4);
					for (uint32_t i = 0; i < length; ++i) b.push_back(std::uint8_t(length == 4 ? value >> (8 * (3 - i)) : value));
					b.insert(b.end(), { 0, 0, 0, 0 });
				}
				b.insert(b.end(), { 0, 0, 0, 0, 'I', 'D', 'A', 'T' });
				const auto header = br::import::ReadImageHeader(b);
				Require(header.has_value(), "a PNG header reads");
				return *br::import::AutoColorSpaceIsSrgb(*header);
			};
			Require(png(8, 2, nullptr, 0) && png(8, 6, nullptr, 0) && png(8, 3, nullptr, 0), "8-bit RGB, RGBA and palette PNGs are sRGB");
			Require(!png(8, 0, nullptr, 0) && !png(16, 2, nullptr, 0), "grey and 16-bit PNGs are raw");
			Require(!png(8, 2, "gAMA", 100000) && png(16, 2, "sRGB", 0) && png(8, 0, "gAMA", 45455), "a PNG's own colour space wins");
			const auto bc5 = br::import::ReadImageHeader(rgNormal);
			Require(bc5 && bc5->twoChannelUnorm && !*br::import::AutoColorSpaceIsSrgb(*bc5), "a BC5 file is two-channel and raw");

			// A legacy DDS with a D3DFMT float code (113, A16B16G16R16F), and a KTX2 by its descriptor's transfer function.
			std::vector<std::uint8_t> half(128, 0u);
			std::copy_n("DDS ", 4, half.begin());
			half[80] = 4u; // DDPF_FOURCC
			half[84] = 113u;
			const auto halfHeader = br::import::ReadImageHeader(half);
			Require(halfHeader && halfHeader->channels == 4u && !*br::import::AutoColorSpaceIsSrgb(*halfHeader), "a legacy half-float DDS is raw");
			const auto ktx2 = [](std::uint8_t format, std::uint8_t transfer) {
				const std::array<std::uint8_t, 12> identifier{ 0xAB, 'K', 'T', 'X', ' ', '2', '0', 0xBB, '\r', '\n', 0x1A, '\n' };
				std::vector<std::uint8_t> b(128, 0u);
				std::copy(identifier.begin(), identifier.end(), b.begin());
				b[12] = format; // vkFormat
				b[48] = 80u;    // the descriptor's offset
				b[80 + 14] = transfer;
				return br::import::ReadImageHeader(b);
			};
			const auto srgbKtx2 = ktx2(146u, 2u), linearKtx2 = ktx2(141u, 1u);
			Require(srgbKtx2 && *br::import::AutoColorSpaceIsSrgb(*srgbKtx2), "an sRGB BC7 KTX2 is sRGB");
			Require(linearKtx2 && linearKtx2->twoChannelUnorm && !*br::import::AutoColorSpaceIsSrgb(*linearKtx2), "a BC5 KTX2 is two-channel and raw");
		}

		// A height texture with a scale and a bias displaces: the network leaves the texture out, the row takes the range, and the
		// program reads the row's atlas once the row takes object Reyes.
		{
			const std::optional<MaterialGraphSource> height = USDLoader::ReadMaterialNetwork(material("/W/Height"), &why);
			Require(height && height->kind == MaterialGraphSourceKind::Network && height->displacement, "a height texture's network reads: " + why);
			Require(USDLoader::MaterialNetworkImages(height->network).empty(), "the height texture is the row's, not the network's");
			const std::optional<MaterialGraphSource> flat = USDLoader::ReadMaterialNetwork(material("/W/Flat"), &why);
			Require(flat && !flat->displacement, "a network without displacement: " + why);
			const auto displacementOf = [&](const char* path) { return USDLoader::ReadMaterialNetworkDisplacement(material(path), &why); };
			const auto direct = displacementOf("/W/Height"), node = displacementOf("/W/HeightNode"), texture = displacementOf("/W/HeightTexture");
			Require(direct && node && texture && !displacementOf("/W/Flat") && why.empty(), "the displacements read");
			for (const auto& d : { *direct, *texture }) {
				Require(d.file == "height.png" && !d.srgb && d.scale == 0.25f && d.bias == -0.1f, "the texture's scale and bias");
			}
			Require(node->scale == 0.5f && node->bias == -0.2f, "ND_displacement_float's scale multiplies both");

			MaterialDescription row;
			row.heightMap = Tex("height.png", 1.0f, { 0u });
			row.heightMap.sourceColorSpace = TextureSourceColorSpace::Raw;
			USDLoader::ApplyMaterialNetworkDisplacement(*direct, row);
			Require(row.enableGeometricDisplacement && row.heightMapScale == MaterialDescription{}.heightMapScale && row.geometricDisplacementMin == -0.1f &&
						row.geometricDisplacementMax == -0.1f + 0.25f, "the row's range");
			const auto build = [&](const MaterialGraphSource& source, const MaterialDescription& description) {
				MaterialGraphSource s = source;
				s.row = std::make_shared<const MaterialDescription>(description);
				MaterialDescriptionGraph g = br::materials::BuildMaterialGraphSourceGraph(s);
				Require(g.error.empty(), "the displaced network builds: " + g.error);
				return g;
			};
			const MaterialDescriptionGraph plain = build(*flat, row);
			Require(!build(*height, row).graph.outputs.displacement.Valid(), "no displacement without the object Reyes atlas");
			// On a mesh without the atlas the material is the description's, with its parallax.
			const auto unbakedFrom = [&](const MaterialGraphSource& graphSource) {
				MaterialGraphSource s = graphSource;
				s.row = std::make_shared<const MaterialDescription>(row);
				return Material::CreateFromGraphSource(s, MaterialSourceFamily::Usd);
			};
			const auto hasParallax = [](const Material& m) { return (m.GetData().materialFlags & MaterialFlags::MATERIAL_PARALLAX) != 0u; };
			const auto unbaked = unbakedFrom(*height), described = Material::CreateShared(row, MaterialSourceFamily::Usd);
			Require(!unbaked->GetGraphSource() && hasParallax(*unbaked) && unbaked->GetData().materialFlags == described->GetData().materialFlags &&
						unbaked->GetData().heightMapScale == described->GetData().heightMapScale, "an unbaked height keeps the description's parallax");
			Require(unbakedFrom(*flat)->GetGraphSource() != nullptr, "a network without displacement stays a network");
			row.objectSurfaceSamplingMode = ObjectSurfaceSamplingMode::AtlasBakedHeight;
			row.geometricDisplacementOptIn = true;
			row.heightMap.uvSetName = "__object_reyes_atlas_height";
			row.heightMap.uvSetIndex = 1u;
			Require(!build(*flat, row).graph.outputs.displacement.Valid(), "a network without displacement ignores the row's atlas");
			const MaterialDescriptionGraph reyes = build(*height, row);
			Require(reyes.graph.outputs.displacement.Valid() && reyes.textures.contains("height.png"), "the program displaces by the row's atlas");
			Require(reyes.arguments.roughness == plain.arguments.roughness && reyes.arguments.metalness == plain.arguments.metalness,
				"the displacement does not change the proxy's surface");

			const org::materials::graph::CompileResult rc = org::materials::graph::CompileMaterial(reyes.graph, Host(), Options());
			Require(rc.Ok() && rc.program, "the displaced network compiles:\n" + org::materials::graph::FormatDiagnostics(rc.diagnostics));
			const org::materials::graph::ProgramSlice* slice = rc.program->FindSlice("displacement");
			Require(slice && slice->present && slice->samples == 1u, "the displacement slice samples the atlas once");
			const std::optional<double> bound = org::materials::graph::DisplacementBound(*rc.program, rc.instance,
				{ { br::materials::kDisplacementScaleInput, { 1.0, 1.0 } } });
			Require(bound && std::abs(*bound - 0.15) < 1.0e-5, "the slice's bound is the range's larger end");
			// The material: object Reyes' raster flag and range on the row, as a description's.
			MaterialGraphSource source = *height;
			source.row = std::make_shared<const MaterialDescription>(row);
			const auto made = Material::CreateFromGraphSource(source, MaterialSourceFamily::Usd);
			const auto isDisplaced = [](const Material& m) {
				return (static_cast<uint32_t>(m.Technique().rasterFlags) & static_cast<uint32_t>(MaterialRasterFlags::MaterialRasterFlagsGeometricDisplacement)) != 0u;
			};
			Require(isDisplaced(*made) && made->GetData().geometricDisplacementEnabled == 1u && made->GetData().geometricDisplacementMin == -0.1f &&
						made->GetData().heightUvSetIndex == 1u, "the material displaces");
			Require(made->GetGraphSource() && made->GetGraphSource()->kind == MaterialGraphSourceKind::Network && !hasParallax(*made),
				"a baked height stays a network");
			// A bake's row names the atlas before the host binds its texture.
			MaterialDescription unbound = row;
			unbound.heightMap.texture.reset();
			unbound.heightMap.sourcePath.clear();
			source.row = std::make_shared<const MaterialDescription>(unbound);
			Require(Material::CreateFromGraphSource(source, MaterialSourceFamily::Usd)->GetGraphSource() != nullptr, "an atlas not bound yet stays a network");
			source.row = std::make_shared<const MaterialDescription>(row);
			// The headless extractor's displacement is the importer's.
			for (const char* path : { "/W/Height", "/W/HeightNode", "/W/HeightTexture", "/W/HeightGreen", "/W/Displaced", "/W/Flat" }) {
				USDLoader::MaterialTemplateRecord live;
				live.desc = USDLoader::ParseUsdShadeMaterial(material(path), {}, stage, false, false);
				USDLoader::ReadUsdMaterialSource(material(path), stage, false, live);
				USDLoader::ApplyTestReyesAnyHeight(live.desc);
				const MaterialDescription headless = USDMaterialCache::ExtractMaterialDescription(material(path));
				const TextureAndConstant &a = live.desc.heightMap, &b = headless.heightMap;
				Require(a.sourcePath == b.sourcePath && a.uvSetName == b.uvSetName && a.channels == b.channels && a.sourceColorSpace == b.sourceColorSpace &&
							live.desc.enableGeometricDisplacement == headless.enableGeometricDisplacement &&
							live.desc.heightMapScale == headless.heightMapScale &&
							live.desc.geometricDisplacementMin == headless.geometricDisplacementMin &&
							live.desc.geometricDisplacementMax == headless.geometricDisplacementMax,
					std::string("the headless displacement is the importer's: ") + path);
			}
			const MaterialDescription extracted = USDMaterialCache::ExtractMaterialDescription(material("/W/Height"));
			Require(extracted.heightMap.sourcePath == "height.png" && extracted.enableGeometricDisplacement &&
						extracted.geometricDisplacementMin == -0.1f && extracted.geometricDisplacementMax == -0.1f + 0.25f, "the headless height map and range");
			source.displacement = false;
			Require(!isDisplaced(*Material::CreateFromGraphSource(source, MaterialSourceFamily::Usd)), "a network without displacement makes no displaced material");
			// The same atlas from a description: equal slices share one displacement case (reported, not required).
			const org::materials::graph::CompileResult dc = org::materials::graph::CompileMaterial(BuildMaterialDescriptionGraph(row).graph, Host(), Options());
			Require(dc.Ok() && dc.program, "the description compiles");
			std::printf("       usd displacement: the network's slice %s the description's displacement case\n",
				org::materials::graph::GenerateProgramHlsl(*rc.program, Host()).displacementKey ==
						org::materials::graph::GenerateProgramHlsl(*dc.program, Host()).displacementKey ? "shares" : "does not share");
		}
		// Any other displacement, and BRNifly's content (W139), keep their descriptions.
		Require(!USDLoader::ReadMaterialNetwork(material("/W/Displaced"), &why) && why.find("constant") != std::string::npos, "a constant displacement keeps the description");
		Require(!USDLoader::ReadMaterialNetwork(material("/W/HeightGreen"), &why) && why.find("channel 'g'") != std::string::npos, "a green height keeps the description");
		Require(!USDLoader::ReadMaterialNetwork(material("/W/Nifly"), &why), "BRNifly's content keeps the description");

		// The manifest stores the source (version 14) and rejects a manifest of another version.
		_putenv_s("SARP_CACHE_ROOT", (dir / "cache").string().c_str());
		const std::string id = (dir / "manifest_test.usda").string();
		USDMaterialCache::AssemblyEntry assembly;
		assembly.identity.sourceIdentifier = id;
		assembly.palette.resize(2u);
		assembly.palette[0].material.name = "First";
		USDMaterialCache::AssemblyMaterialEntry& entry = assembly.palette[1];
		entry.material.name = "Net";
		entry.source = *net;
		entry.source->displacement = true;
		Require(USDMaterialCache::SaveAssemblyMaterialManifest(id, { assembly }), "the manifest saves");
		const auto loaded = USDMaterialCache::LoadAssemblyMaterialManifest(id);
		Require(loaded && loaded->size() == 1u && (*loaded)[0].palette.size() == 2u, "the manifest keeps the slots of an assembly");
		const auto& stored = (*loaded)[0].palette[1];
		Require((*loaded)[0].palette[0].material.name == "First" && !(*loaded)[0].palette[0].source && stored.source &&
					stored.source->kind == MaterialGraphSourceKind::Network && stored.source->network == net->network && stored.source->displacement &&
					stored.material.name == "Net",
			"the manifest round-trips the network");
		std::string canonical = id;
		std::replace(canonical.begin(), canonical.end(), '/', '\\');
		std::transform(canonical.begin(), canonical.end(), canonical.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		const std::filesystem::path file = org::clod::CLodCache::GetCacheFilePathForSource(L"usd_assembly_materials_v1.bin", canonical);
		{
			std::fstream f(file, std::ios::in | std::ios::out | std::ios::binary);
			Require(f.good(), "the manifest file is where the cache puts it");
			const std::uint32_t stale = USDMaterialCache::kManifestVersion - 1u;
			f.seekp(4);
			f.write(reinterpret_cast<const char*>(&stale), sizeof(stale));
		}
		Require(!USDMaterialCache::LoadAssemblyMaterialManifest(id), "a manifest of the previous version is rejected");
		std::printf("[pass] usd networks: network = document (program %016llx), preview %zu nodes, manifest version %u round-trips, version %u rejected\n",
			static_cast<unsigned long long>(org::materials::graph::CompileMaterial(netGraph.graph, Host(), Options()).program->hash.value), preview->network.nodes.size(),
			USDMaterialCache::kManifestVersion, USDMaterialCache::kManifestVersion - 1u);
#endif
	}

} // namespace

// CLod draws a mesh in the phases of one material, so a palette cannot hold blended and other materials.
void PaletteOfOneKind() {
	const auto material = [](BlendState blend) {
		MaterialDescription row;
		row.name = "palette_kind";
		row.blendState = blend;
		row.alphaCutoff = 0.5f;
		return Material::CreateShared(row, MaterialSourceFamily::Usd);
	};
	const auto opaque = material(BlendState::BLEND_STATE_OPAQUE), masked = material(BlendState::BLEND_STATE_MASK), blended = material(BlendState::BLEND_STATE_BLEND);
	Require(!opaque->Technique().DrawsBlended() && !masked->Technique().DrawsBlended() && blended->Technique().DrawsBlended(), "only the blended material draws blended");
	const auto refusal = [](std::vector<std::shared_ptr<Material>> palette) {
		org::clod::ClusterLODPrebuiltData data;
		data.materialSlotCount = static_cast<uint32_t>(palette.size()) + 1u; // the empty last slot stops a palette of one kind
		palette.push_back(nullptr);
		std::string reason;
		Require(!CreateClusterLODMergedMesh(std::move(data), std::move(palette), &reason), "the palette is refused");
		return reason;
	};
	Require(refusal({ opaque, blended }).find("mixes blended") != std::string::npos, "a blended material among opaque ones is an error");
	Require(refusal({ blended, masked }).find("mixes blended") != std::string::npos, "a masked material among blended ones is an error");
	Require(refusal({ opaque, masked }).find("has no material") != std::string::npos, "opaque and masked materials share a palette");
	Require(refusal({ blended, blended }).find("has no material") != std::string::npos, "blended materials share a palette");
}

int main() {
	example_kinds::RegisterExampleKinds({}); // EXTERNAL_DIFFUSE and its schema (stage 4e)
#if defined(TERRAIN_MTLX_LIBRARIES)
	// The terrain material's document from the source trees (the staged folders are the renderer's).
	br::render::SetBrTerrainMaterialSources({ TERRAIN_MTLX_LIBRARIES, TERRAIN_ORGMLIB_DIR, TERRAIN_SHADERS_DIR });
#endif
	int failed = 0;
	for (const auto& [name, test] : { std::pair{ "ParallelFor executor", &TestParallelForExecutor }, std::pair{ "gaps", &TestGaps }, std::pair{ "a palette of one kind", &PaletteOfOneKind }, std::pair{ "transmission thickness", &TestTransmissionThickness }, std::pair{ "terrain", &TestTerrain }, std::pair{ "files", &TestFiles }, std::pair{ "skyrim", &TestSkyrim }, std::pair{ "corpus and sweep", &TestCorpusAndSweep }, std::pair{ "usd networks", &TestUsdNetworks } }) {
		try {
			test();
		} catch (const std::exception& e) {
			std::printf("[FAIL] %s: %s\n", name, e.what());
			++failed;
		}
	}
	return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
