// MaterialDescription -> slab lowering (docs/material/Slab_Implementation_Plan.md P0.7, P1.3). Each case builds a
// description the way an importer does, lowers it, checks the reasons and graph, then evaluates the slab's inputs on the
// CPU with known texels and checks the optical parameters against the source's meaning (Slab_Technical_Guide.md Â§8.1).
// Textures are bound by sourcePath only, so no GPU or texture asset is needed.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <stdexcept>
#include <string>

#include <BasicRenderer/Assets/Import/CLodCache.h>
#include <BasicRenderer/Assets/Import/SceneCache.h>
#include <nlohmann/json.hpp>
#include <BasicRenderer/Assets/Import/USDMaterialCache.h>
#include <BasicRenderer/Generated/ImportConverterFingerprint.h>

#include "BasicRenderer/Assets/Material.h"
#include "BasicRenderer/Assets/MaterialDescription.h"
#include "Integrations/Materials/MaterialDescriptionLowering.h"
#include "Integrations/Materials/Store/MaterialSlabRow.h"
#include "SlabCore/SlabCompiler.h"
#include "SlabCore/SlabProgram.h"
#include "SlabCore/SlabReference.h"
#include "SlabCore/SlabValidate.h"

namespace LoweringReason = br::materials::LoweringReason;
using br::materials::LowerMaterialDescription;
using br::materials::MaterialLoweringResult;

namespace {

	void Require(bool condition, const std::string& message) {
		if (!condition) {
			throw std::runtime_error(message);
		}
	}

	bool Near(double a, double b, double tolerance = 1.0e-6) {
		return std::abs(a - b) <= tolerance;
	}

	void RequireVec(const slab::Vec3& v, double x, double y, double z, const std::string& what) {
		char buffer[256];
		std::snprintf(buffer, sizeof(buffer), "%s: (%.6f, %.6f, %.6f), expected (%.6f, %.6f, %.6f)", what.c_str(), v.x, v.y, v.z, x, y, z);
		Require(Near(v.x, x) && Near(v.y, y) && Near(v.z, z), buffer);
	}

	// Texels by texture source path; channels select from the RGBA texel.
	slab::TexelSampler Texels(std::map<std::string, std::array<double, 4>> texels) {
		return [texels = std::move(texels)](const slab::SlabGraph& graph, const slab::ValueNode& node) {
			std::array<double, 4> texel = { 1.0, 1.0, 1.0, 1.0 };
			if (const auto it = texels.find(graph.textures[node.texture].sourcePath); it != texels.end()) {
				texel = it->second;
			}
			std::array<double, 4> out = { 0.0, 0.0, 0.0, 0.0 };
			for (uint32_t c = 0; c < node.components; ++c) {
				out[c] = texel[node.channels[c]];
			}
			return out;
		};
	}

	MaterialLoweringResult LowerValid(const MaterialDescription& desc) {
		MaterialLoweringResult result = LowerMaterialDescription(desc);
		const std::vector<slab::Diagnostic> diagnostics = slab::Validate(result.graph);
		Require(!slab::HasErrors(diagnostics), "lowered graph validates:\n" + slab::FormatDiagnostics(result.graph, diagnostics) + br::materials::DumpLowering(result));
		return result;
	}

	slab::SlabParameters Resolve(const MaterialLoweringResult& result, const slab::TexelSampler& sampler = {}) {
		return slab::ResolveSlabParameters(result.graph, 0, sampler);
	}

	bool Has(uint32_t reasons, uint32_t bit) {
		return (reasons & bit) != 0;
	}

	void TestGltfDielectric() {
		MaterialDescription desc;
		desc.name = "plastic";
		desc.diffuseColor = { 0.5f, 0.3f, 0.2f, 1.0f };
		desc.metallic.factor = 0.0f;
		desc.roughness.factor = 0.4f;
		const MaterialLoweringResult result = LowerValid(desc);
		Require(Has(result.reasons, LoweringReason::SourceLegacyMetallicRoughness), "metallic/roughness source");
		Require(!Has(result.reasons, LoweringReason::SourceLegacySpecularF0), "default F0 is not flagged");
		const slab::SlabParameters p = Resolve(result);
		RequireVec(p.diffuseAlbedo, 0.5, 0.3, 0.2, "diffuse is the base color");
		RequireVec(p.f0, 0.04, 0.04, 0.04, "dielectric F0 is 0.04");
		RequireVec(p.f90, 1.0, 1.0, 1.0, "F90 is 1");
		Require(Near(p.roughness, 0.4f), "roughness factor");
		Require(result.graph.visibility.alphaMode == slab::AlphaMode::Opaque, "opaque");
		Require(slab::AnalyzeProgram(result.graph).programTemplate == slab::ProgramTemplate::Single, "single template");
		Require(result.graph.values.size() <= 8, "constant-only material folds to a handful of constants");
	}

	MaterialDescription MakeTexturedMetal(float metallicFactor) {
		MaterialDescription desc;
		desc.name = "gold";
		desc.diffuseColor = { 1.0f, 1.0f, 1.0f, 1.0f };
		desc.baseColor = TextureAndConstant(nullptr, 1.0f);
		desc.baseColor.sourcePath = "base.png";
		desc.metallic = TextureAndConstant(nullptr, metallicFactor, { 2u });
		desc.metallic.sourcePath = "mr.png";
		desc.roughness = TextureAndConstant(nullptr, 0.8f, { 1u });
		desc.roughness.sourcePath = "mr.png";
		return desc;
	}

	void TestGltfTexturedMetal() {
		const MaterialLoweringResult result = LowerValid(MakeTexturedMetal(1.0f));
		const slab::TexelSampler texels = Texels({ { "base.png", { 0.9, 0.6, 0.2, 1.0 } }, { "mr.png", { 0.0, 0.5, 1.0, 1.0 } } });
		const slab::SlabParameters p = Resolve(result, texels);
		RequireVec(p.diffuseAlbedo, 0.0, 0.0, 0.0, "a metal has no diffuse");
		RequireVec(p.f0, 0.9, 0.6, 0.2, "a metal's F0 is its base color");
		Require(Near(p.roughness, 0.4), "roughness = 0.8 * texel.g");

		// Half metal: diffuse and F0 interpolate independently (guide Â§8.1), not through the base color.
		const slab::TexelSampler half = Texels({ { "base.png", { 0.9, 0.6, 0.2, 1.0 } }, { "mr.png", { 0.0, 0.5, 0.5, 1.0 } } });
		const slab::SlabParameters h = Resolve(result, half);
		RequireVec(h.diffuseAlbedo, 0.45, 0.3, 0.1, "half-metal diffuse = B (1 - m)");
		RequireVec(h.f0, 0.47, 0.32, 0.12, "half-metal F0 = lerp(0.04, B, m)");

		// The metallic/roughness texture is bound once and sampled once.
		Require(result.graph.textures.size() == 2, "base and metallic/roughness textures");
		Require(slab::AnalyzeProgram(result.graph).textureSampleCount == 2, "two texture samples");

		// Program identity: a different metallic factor is an instance edit, not a new program.
		const MaterialLoweringResult other = LowerValid(MakeTexturedMetal(0.7f));
		Require(slab::TopologyHash(other.graph) == slab::TopologyHash(result.graph), "metallic factor is instance data");
		Require(slab::InstanceHash(other.graph) != slab::InstanceHash(result.graph), "metallic factor changes the instance");
	}

	void TestSkyrimColoredF0() {
		MaterialDescription desc;
		desc.name = "skyrim_armor";
		desc.sourceMaterialIdentity = 0x0001234500000007ull;
		desc.diffuseColor = { 0.6f, 0.6f, 0.6f, 1.0f };
		desc.resolvedSpecularF0 = { 0.1f, 0.08f, 0.05f };
		desc.roughness.factor = 0.35f;
		desc.metallic.factor = 0.0f;
		const MaterialLoweringResult result = LowerValid(desc);
		Require(Has(result.reasons, LoweringReason::SourceLegacySpecularF0), "authored F0 is flagged");
		const slab::SlabParameters p = Resolve(result);
		// RGB F0 directly, no IOR round trip and no peak normalization.
		RequireVec(p.f0, 0.1f, 0.08f, 0.05f, "F0 is the resolved specular RGB");
		RequireVec(p.diffuseAlbedo, 0.6f, 0.6f, 0.6f, "diffuse is the base color");
		Require(result.graph.sourceIdentity == desc.sourceMaterialIdentity, "source identity carried");
	}

	void TestEmissionScaling() {
		MaterialDescription desc;
		desc.emissiveColor = { 2.0f, 1.0f, 0.5f, 1.0f };
		desc.emissive.factor = 3.0f;
		const MaterialLoweringResult result = LowerValid(desc);
		Require(Has(result.reasons, LoweringReason::HasEmission), "emission flagged");
		RequireVec(Resolve(result).emission, 6.0, 3.0, 1.5, "emission = color * factor");

		// An emissive texture multiplies the constant.
		desc.emissive.sourcePath = "glow.png";
		const MaterialLoweringResult textured = LowerValid(desc);
		RequireVec(Resolve(textured, Texels({ { "glow.png", { 0.5, 0.5, 1.0, 1.0 } } })).emission, 3.0, 1.5, 1.5, "textured emission");
		Require(textured.graph.textures[0].colorSpace == slab::ColorSpace::Srgb, "emissive textures default to sRGB");

		// No emission at all folds to a zero constant and is not flagged.
		const MaterialLoweringResult dark = LowerValid(MaterialDescription{});
		Require(!Has(dark.reasons, LoweringReason::HasEmission), "no emission");
		Require(!slab::AnalyzeProgram(dark.graph).hasEmission, "program has no emission");
	}

	void TestTwoSidedCutout() {
		MaterialDescription desc;
		desc.name = "leaves";
		desc.diffuseColor = { 1.0f, 1.0f, 1.0f, 1.0f };
		desc.baseColor = TextureAndConstant(nullptr, 1.0f);
		desc.baseColor.sourcePath = "leaf.dds";
		desc.blendState = BlendState::BLEND_STATE_MASK;
		desc.alphaCutoff = 0.33f;
		desc.forceDoubleSided = true;
		const MaterialLoweringResult result = LowerValid(desc);
		Require(Has(result.reasons, LoweringReason::HasCoverage), "coverage flagged");
		Require(result.graph.visibility.alphaMode == slab::AlphaMode::Mask, "mask mode");
		Require(Near(result.graph.visibility.alphaCutoff, 0.33f), "cutoff carried");
		Require(result.graph.visibility.twoSided, "two-sided");
		const slab::SurfaceNode& root = result.graph.nodes[result.graph.root];
		Require(root.kind == slab::NodeKind::Weight, "coverage is the root weight");
		const auto coverage = slab::EvaluateValue(result.graph, root.weight, Texels({ { "leaf.dds", { 0.2, 0.7, 0.1, 0.3 } } }));
		Require(Near(coverage[0], 0.3), "coverage = base color alpha");
		Require(slab::AnalyzeProgram(result.graph).programTemplate == slab::ProgramTemplate::SingleCoverage, "coverage template");
		Require(slab::AnalyzeProgram(result.graph).textureSampleCount == 1, "color and alpha share one sample");
	}

	MaterialDescription MakeCommunityShadersPbr() {
		// What SARP's MaterialBridge builds for a Community Shaders PBR set: OpenPBR from the translator, RMAOS, and
		// PBRFeatures0 as coat.
		MaterialDescription desc;
		desc.name = "cs_pbr";
		desc.diffuseColor = { 0.7f, 0.7f, 0.7f, 1.0f };
		desc.roughness = TextureAndConstant(nullptr, 1.0f, { 0u });
		desc.roughness.sourcePath = "rmaos.dds";
		desc.metallic = TextureAndConstant(nullptr, 1.0f, { 1u });
		desc.metallic.sourcePath = "rmaos.dds";
		desc.materialModel = MaterialModel::OpenPBR;
		desc.openPBR = TranslateLegacyMaterialDescriptionToOpenPBR(desc);
		return desc;
	}

	bool RootIs(const MaterialLoweringResult& lowered, slab::NodeKind kind) {
		return lowered.graph.nodes[lowered.graph.root].kind == kind;
	}

	// Community Shaders PBR's optional features (coat, fuzz, glint) each lower into the slab graph (P5b.1, P5b.2).
	void TestCommunityShadersFeatures() {
		MaterialDescription withCoat = MakeCommunityShadersPbr();
		withCoat.openPBRTextures.coatColor = TextureAndConstant(nullptr, 1.0f, { 0u, 1u, 2u });
		withCoat.openPBRTextures.coatColor.sourcePath = "features0.dds";
		withCoat.openPBR.coatWeight = 1.0f;
		const MaterialLoweringResult coat = LowerValid(withCoat);
		Require(RootIs(coat, slab::NodeKind::Layer), "a coat alone is a Layer");
		Require(Has(coat.reasons, LoweringReason::SourceOpenPBR), "coat reasons");

		MaterialDescription withFuzz = MakeCommunityShadersPbr();
		withFuzz.openPBR.fuzzWeight = 0.5f;
		const MaterialLoweringResult fuzz = LowerValid(withFuzz);
		Require(RootIs(fuzz, slab::NodeKind::Layer), "fuzz is a Layer (P5b.1)");
		MaterialDescription coatAndFuzz = withCoat;
		coatAndFuzz.openPBR.fuzzWeight = 0.5f;
		const MaterialLoweringResult both = LowerValid(coatAndFuzz);
		Require(RootIs(both, slab::NodeKind::Layer), "a coat beside fuzz is a Layer");

		MaterialDescription withGlint = MakeCommunityShadersPbr();
		withGlint.glintEnabled = true;
		const MaterialLoweringResult glint = LowerValid(withGlint);
		Require(Has(glint.reasons, LoweringReason::HasGlint), "glints are the base's distribution variant (P5b.2)");
		MaterialDescription fuzzAndGlint = coatAndFuzz;
		fuzzAndGlint.glintEnabled = true;
		const MaterialLoweringResult glinty = LowerValid(fuzzAndGlint);
		Require(RootIs(glinty, slab::NodeKind::Layer) && Has(glinty.reasons, LoweringReason::HasGlint), "a coat and fuzz beside glints");

		// Without coat, fuzz or glint the same material is a slab, with RMAOS channels sampled from one texture.
		const MaterialLoweringResult plain = LowerValid(MakeCommunityShadersPbr());
		const slab::SlabParameters p = Resolve(plain, Texels({ { "rmaos.dds", { 0.25, 1.0, 0.0, 0.0 } } }));
		RequireVec(p.diffuseAlbedo, 0.0, 0.0, 0.0, "RMAOS metal: no diffuse");
		RequireVec(p.f0, 0.7f, 0.7f, 0.7f, "RMAOS metal: F0 = base color");
		Require(Near(p.roughness, 0.25), "RMAOS roughness from red");
	}

	// An OpenPBR coat lowers to Layer(Weight(coat, coat_weight), base): IOR 1.5 gives F0 0.04, coat_color is the
	// transmittance through the coat. It compiles to the Layer template (single coverage would lose the base).
	void TestCoatLayer() {
		MaterialDescription desc{};
		desc.materialModel = MaterialModel::OpenPBR;
		desc.openPBR.baseColor = { 0.6f, 0.3f, 0.2f };
		desc.openPBR.coatWeight = 0.75f;
		desc.openPBR.coatIor = 1.5f;
		desc.openPBR.coatRoughness = 0.1f;
		desc.openPBR.coatColor = { 0.9f, 0.8f, 0.7f };
		const MaterialLoweringResult lowered = LowerValid(desc);
		const slab::SlabGraph& g = lowered.graph;
		const slab::SurfaceNode& root = g.nodes[g.root];
		Require(root.kind == slab::NodeKind::Layer, "coat lowers to a Layer");
		const slab::SurfaceNode& top = g.nodes[root.a];
		Require(top.kind == slab::NodeKind::Weight && g.nodes[top.a].kind == slab::NodeKind::Slab, "the coat is weighted by coat_weight");
		const slab::SlabParameters coat = slab::ResolveSlabParameters(g, g.nodes[top.a].slab, Texels({}));
		Require(coat.hasMedium && Near(coat.f0.x, 0.04) && Near(coat.roughness, 0.1), "coat interface");
		RequireVec(coat.mediumTransmittance, std::sqrt(0.9), std::sqrt(0.8), std::sqrt(0.7), "one passage through the coat is sqrt(coat_color) (OpenPBR 1.1 coat)");
		const slab::CompileResult compiled = slab::CompileSurface(g);
		Require(compiled.valid && compiled.selectedTier >= 0, "coat compiles");
		Require(compiled.tiers[compiled.selectedTier].program.programTemplate == slab::ProgramTemplate::Layer, "coat selects the Layer template");
	}

	// OpenPBR fuzz (P5b.1) lowers to Layer(Weight(fuzz, fuzz_weight), everything else): a fuzz slab (SlabDesc::kind) with
	// the fuzz colour and roughness, outermost, over the coat when there is one (Layer2).
	void TestFuzzLayer() {
		MaterialDescription desc{};
		desc.materialModel = MaterialModel::OpenPBR;
		desc.openPBR.baseColor = { 0.6f, 0.1f, 0.2f };
		desc.openPBR.fuzzWeight = 0.8f;
		desc.openPBR.fuzzColor = { 0.9f, 0.5f, 0.6f };
		desc.openPBR.fuzzRoughness = 0.4f;
		const MaterialLoweringResult lowered = LowerValid(desc);
		Require(lowered.reasons == LoweringReason::SourceOpenPBR, "fuzz lowers with no other reason");
		const slab::SlabGraph& g = lowered.graph;
		const slab::SurfaceNode& root = g.nodes[g.root];
		Require(root.kind == slab::NodeKind::Layer, "fuzz lowers to a Layer");
		const slab::SurfaceNode& top = g.nodes[root.a];
		Require(top.kind == slab::NodeKind::Weight && g.nodes[top.a].kind == slab::NodeKind::Slab, "the fuzz is weighted by fuzz_weight");
		const slab::SlabParameters fuzz = slab::ResolveSlabParameters(g, g.nodes[top.a].slab, Texels({}));
		Require(fuzz.kind == slab::ClosureKind::Fuzz && !fuzz.hasMedium && Near(fuzz.roughness, 0.4), "fuzz slab");
		RequireVec(fuzz.diffuseAlbedo, 0.9, 0.5, 0.6, "the fuzz slab's colour");
		Require(slab::AnalyzeProgram(g).programTemplate == slab::ProgramTemplate::Layer, "fuzz alone is the Layer template");

		desc.openPBR.coatWeight = 0.5f;
		const MaterialLoweringResult coated = LowerValid(desc);
		const slab::SlabGraph& c = coated.graph;
		Require(slab::AnalyzeProgram(c).programTemplate == slab::ProgramTemplate::Layer2, "fuzz over a coat is the Layer2 template");
		const slab::SurfaceNode& outer = c.nodes[c.root];
		Require(c.slabs[c.nodes[c.nodes[outer.a].a].slab].kind == slab::ClosureKind::Fuzz, "the fuzz is outermost");
		Require(c.nodes[outer.b].kind == slab::NodeKind::Layer, "the coat's Layer lies under the fuzz");
		const slab::CompileResult compiled = slab::CompileSurface(c);
		Require(compiled.valid && compiled.tiers.back().closureCount == 3, "fuzz over a coat compiles three closures");
		std::printf("%s", br::materials::DumpLowering(coated).c_str());
	}

	void TestOpenPBRSpecular() {
		MaterialDescription desc;
		desc.materialModel = MaterialModel::OpenPBR;
		desc.openPBR.baseColor = { 0.5f, 0.5f, 0.5f };
		desc.openPBR.specularIor = 1.5f;
		desc.openPBR.specularWeight = 0.5f;
		desc.openPBR.baseDiffuseRoughness = 0.3f;
		desc.openPBR.subsurfaceWeight = 0.2f;
		const MaterialLoweringResult result = LowerValid(desc);
		Require(Has(result.reasons, LoweringReason::IgnoredSubsurface), "subsurface reported as ignored");
		const slab::SlabParameters p = Resolve(result);
		RequireVec(p.f0, 0.02, 0.02, 0.02, "F0 = F0(1.5) * specular weight");
		Require(Near(p.diffuseRoughness, 0.3f), "diffuse roughness carried");

		desc.openPBR.baseMetalness = 1.0f;
		desc.openPBR.specularColor = { 1.0f, 0.8f, 0.6f };
		const MaterialLoweringResult metal = LowerValid(desc);
		Require(Has(metal.reasons, LoweringReason::ApproximateF82Tint), "tinted metal reports the F82 approximation");
		RequireVec(Resolve(metal).f0, 0.25, 0.25, 0.25, "OpenPBR metal F0 = specular weight * base color");
	}

	void TestNormalAndDump() {
		MaterialDescription desc;
		desc.name = "bricks";
		desc.sourceMaterialIdentity = 0xabcdefull;
		desc.normal = TextureAndConstant(nullptr, 0.75f, { 0u, 1u, 4u });
		desc.normal.sourcePath = "bricks_n.png";
		desc.invertNormalGreen = true;
		const MaterialLoweringResult result = LowerValid(desc);
		const slab::NormalInput& normal = result.graph.slabs[0].normal;
		Require(normal.HasMap() && normal.reconstructZ && normal.invertGreen, "two-channel OpenGL normal map");
		Require(Near(normal.scale, 0.75), "normal scale");
		Require(result.graph.textures[normal.texture].usage == slab::TextureUsage::Normal, "normal usage");
		const std::string dump = br::materials::DumpLowering(result);
		Require(dump.find("identity=0x0000000000abcdef") != std::string::npos && dump.find("reconstruct_z invert_green") != std::string::npos,
			"dump shows identity and normal convention:\n" + dump);
		std::printf("%s", dump.c_str());
	}

	// The per-slot slab row (plan P3.1): its template, tier and closure count are what evaluation writes into the header,
	// and its topology hash names the shared program (SlabProgramRegistry). Constants and textures do not change the hash;
	// the coat does.
	void TestSlabRow() {
		MaterialDescription coat{};
		coat.materialModel = MaterialModel::OpenPBR;
		coat.openPBR.baseColor = { 0.6f, 0.3f, 0.2f };
		coat.openPBR.coatWeight = 0.75f;
		coat.openPBR.coatIor = 1.5f;
		coat.openPBR.coatColor = { 0.9f, 0.8f, 0.7f };
		const PerMaterialSlabCB coatRow = BuildSlabMaterialRow(coat);
		Require(coatRow.programTemplate == static_cast<uint32_t>(slab::ProgramTemplate::Layer) && coatRow.tier == 1u && coatRow.closureCount == 2u,
			"a coat is a Layer row: tier 1, two closures");
		Require(coatRow.programId == 0u, "the program id is the registry's, set when the row is journaled");
		const uint64_t coatHash = (static_cast<uint64_t>(coatRow.topologyHashHigh) << 32u) | coatRow.topologyHashLow;
		Require(coatHash != 0u, "topology hash");

		MaterialDescription otherCoat = coat;
		otherCoat.openPBR.baseColor = { 0.1f, 0.9f, 0.1f };
		otherCoat.openPBR.coatWeight = 0.25f;
		otherCoat.openPBR.coatColor = { 0.5f, 0.5f, 0.5f };
		const PerMaterialSlabCB otherRow = BuildSlabMaterialRow(otherCoat);
		Require(otherRow.topologyHashLow == coatRow.topologyHashLow && otherRow.topologyHashHigh == coatRow.topologyHashHigh,
			"constants do not change the program");

		MaterialDescription plain = coat;
		plain.openPBR.coatWeight = 0.0f;
		const PerMaterialSlabCB plainRow = BuildSlabMaterialRow(plain);
		Require(plainRow.programTemplate == static_cast<uint32_t>(slab::ProgramTemplate::Single) && plainRow.tier == 0u && plainRow.closureCount == 1u,
			"no coat is a Single row");
		Require(plainRow.topologyHashLow != coatRow.topologyHashLow || plainRow.topologyHashHigh != coatRow.topologyHashHigh,
			"the coat changes the program");

		MaterialDescription fuzzed = coat;
		fuzzed.openPBR.fuzzWeight = 0.5f;
		const PerMaterialSlabCB fuzzRow = BuildSlabMaterialRow(fuzzed);
		Require(fuzzRow.programTemplate == static_cast<uint32_t>(slab::ProgramTemplate::Layer2) && fuzzRow.tier == 2u && fuzzRow.closureCount == 3u,
			"a fuzz over a coat is a Layer2 row: tier 2, three closures");

		// Glints add no closure: the row of a glinted coat is the coat's (the variant rides on closure 0, P5b.2).
		MaterialDescription glinted = coat;
		glinted.glintEnabled = true;
		const PerMaterialSlabCB glintedRow = BuildSlabMaterialRow(glinted);
		Require(glintedRow.programTemplate == coatRow.programTemplate && glintedRow.tier == coatRow.tier &&
			glintedRow.closureCount == coatRow.closureCount && glintedRow.topologyHashLow == coatRow.topologyHashLow &&
			glintedRow.topologyHashHigh == coatRow.topologyHashHigh,
			"a glinted coat's row is the coat's");
	}

	// The USD assembly material manifest (plan P3.6): a description replayed from it lowers exactly as the imported one, and a
	// manifest written by an older version is rejected rather than misread.
	void TestManifestRoundTrip() {
		MaterialDescription desc{};
		desc.materialModel = MaterialModel::OpenPBR;
		desc.name = "/Looks/manifest_round_trip";
		desc.sourceMaterialIdentity = 0x1234567890abcdefull;
		desc.semanticFamily = 3u;
		desc.surfaceFlags = 0x5u;
		desc.diagnosticReason = 7u;
		desc.resolvedSpecularF0 = { 0.08f, 0.06f, 0.05f };
		desc.legacySpecularColor = { 0.9f, 0.8f, 0.7f };
		desc.legacySpecularStrength = 0.6f;
		desc.sourceGlossiness = 0.25f;
		desc.glossToRoughnessConvention = 1u;
		desc.openPBR.baseColor = { 0.6f, 0.3f, 0.2f };
		desc.openPBR.coatWeight = 0.75f;
		desc.openPBR.coatColor = { 0.9f, 0.8f, 0.7f };
		desc.openPBRTextures.coatColor = TextureAndConstant(nullptr, 1.0f, { 0u, 1u, 2u });
		desc.openPBRTextures.coatColor.sourcePath = "coat_tint.png";
		desc.baseColor.sourcePath = "albedo.png";
		desc.baseColor.channels = { 0u, 1u, 2u, 3u };
		// Program textures (binding span roles, P3.3): more than any importer produces today.
		for (std::uint32_t role = 8u; role < 32u; role += 3u) {
			MaterialAdditionalTexture additional;
			additional.role = role;
			additional.color = (role & 1u) != 0u;
			additional.binding = TextureAndConstant(nullptr, 0.5f + 0.01f * role, { role & 3u });
			additional.binding.uvSetIndex = role % 3u;
			additional.binding.sourcePath = "program_" + std::to_string(role) + ".png";
			desc.additionalTextures.push_back(additional);
		}

		// Version 12: the source family and a registered closure kind (P5b.5).
		desc.sourceFamily = MaterialSourceFamily::Usd;
		desc.extensionKind = MaterialExtensionKind{ "EXTERNAL_DIFFUSE", { 0.25f, 0.5f, 0.75f } };

		const std::string source = "slab-lowering-tests://manifest_round_trip.usda";
		USDMaterialCache::AssemblyMaterialEntry entry;
		entry.identity.sourceIdentifier = source;
		entry.identity.primPath = "/root/mesh";
		entry.material = desc;
		Require(USDMaterialCache::SaveAssemblyMaterialManifest(source, { entry }), "save the manifest");
		const auto loaded = USDMaterialCache::LoadAssemblyMaterialManifest(source);
		Require(loaded && loaded->size() == 1u, "load the manifest");
		const MaterialDescription& replay = loaded->front().material;
		Require(replay.sourceMaterialIdentity == desc.sourceMaterialIdentity && replay.semanticFamily == 3u && replay.surfaceFlags == 0x5u &&
			replay.diagnosticReason == 7u && replay.resolvedSpecularF0.x == 0.08f && replay.legacySpecularStrength == 0.6f &&
			replay.sourceGlossiness == 0.25f && replay.glossToRoughnessConvention == 1u, "version 8 source fields round-trip");
		Require(replay.additionalTextures.size() == desc.additionalTextures.size(), "version 9 program textures round-trip");
		Require(replay.sourceFamily == desc.sourceFamily && replay.extensionKind == desc.extensionKind,
			"version 12 source family and closure kind round-trip");
		for (std::size_t i = 0; i < desc.additionalTextures.size(); ++i) {
			const auto& a = desc.additionalTextures[i];
			const auto& b = replay.additionalTextures[i];
			Require(a.role == b.role && a.color == b.color && a.binding.factor.Get() == b.binding.factor.Get() &&
				a.binding.channels == b.binding.channels && a.binding.uvSetIndex == b.binding.uvSetIndex &&
				a.binding.sourcePath == b.binding.sourcePath, "program texture " + std::to_string(i) + " round-trips");
		}
		const std::string fresh = br::materials::DumpLowering(LowerValid(desc));
		const std::string replayed = br::materials::DumpLowering(LowerValid(replay));
		Require(fresh == replayed, "a replayed description lowers like the imported one:\n" + fresh + "\nvs\n" + replayed);

		// Rewrite the version field (after the 4-byte magic) to 8: the reader must reject the file.
		std::string canonical = source;
		std::replace(canonical.begin(), canonical.end(), '/', '\\');
		const std::filesystem::path path = CLodCache::GetCacheFilePathForSource(L"usd_assembly_materials_v1.bin", canonical);
		{
			std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
			Require(file.good(), "open the manifest at " + path.string());
			const std::uint32_t oldVersion = 8u;
			file.seekp(4);
			file.write(reinterpret_cast<const char*>(&oldVersion), sizeof(oldVersion));
		}
		Require(!USDMaterialCache::LoadAssemblyMaterialManifest(source).has_value(), "a version 8 manifest is rejected");
		// A current-version manifest written by other converter code (the fingerprint after the version) is rejected too.
		Require(USDMaterialCache::SaveAssemblyMaterialManifest(source, { entry }), "save the manifest again");
		Require(USDMaterialCache::LoadAssemblyMaterialManifest(source).has_value(), "the rewritten manifest loads");
		{
			std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
			Require(file.good(), "open the manifest at " + path.string());
			const std::uint64_t otherFingerprint = ~br::generated::kImportConverterFingerprint;
			file.seekp(8);
			file.write(reinterpret_cast<const char*>(&otherFingerprint), sizeof(otherFingerprint));
		}
		Require(!USDMaterialCache::LoadAssemblyMaterialManifest(source).has_value(), "a manifest of other converter code is rejected");
		USDMaterialCache::RemoveAssemblyMaterialManifest(source);
	}

	// The glTF scene cache (P5.2): an OpenPBR description with a coat slot and recorded transmission survives the JSON round
	// trip and lowers like the live one; a section of an older material version is served from its source instead.
	void TestSceneCacheRoundTrip() {
		using br::import::SceneCacheTextureSlot;
		br::import::SceneCacheDescription scene;
		scene.sourceIdentifier = "slab-lowering-tests://scene_cache.gltf";
		br::import::SceneCacheImage image;
		image.file = "clearcoat.png";
		scene.images.push_back(image);
		scene.textures.push_back(br::import::SceneCacheTexture{});
		br::import::SceneCacheMaterial material;
		MaterialDescription& desc = material.description;
		desc.name = "scene_cache_coat";
		desc.materialModel = MaterialModel::OpenPBR;
		desc.resolvedSpecularF0 = { 0.17f, 0.17f, 0.17f };
		desc.openPBR.baseColor = { 0.7f, 0.08f, 0.05f };
		desc.openPBR.specularIor = 2.4f;
		desc.openPBR.coatWeight = 1.0f;
		desc.openPBR.coatRoughness = 0.03f;
		desc.openPBR.coatIor = 1.5f;
		desc.openPBR.transmissionWeight = 0.5f;
		desc.openPBR.transmissionColor = { 0.6f, 0.9f, 0.7f };
		desc.openPBR.transmissionDepth = 0.5f;
		desc.openPBR.geometryThinWalled = true;
		desc.openPBRTextures.coatWeight = TextureAndConstant(nullptr, 1.0f, { 0u });
		desc.openPBRTextures.coatWeight.sourcePath = "clearcoat.png";
		desc.uvTransform.offset = { 0.25f, -0.5f };
		desc.uvTransform.rotation = 0.3f;
		material.textures[static_cast<size_t>(SceneCacheTextureSlot::CoatWeight)] = 0;
		scene.materials.push_back(material);

		const nlohmann::json json = br::import::SceneCacheToJson(scene);
		const br::import::SceneCacheDescription replay = br::import::SceneCacheFromJson(json);
		Require(replay.notCacheableReason.empty(), "a current section is cacheable: " + replay.notCacheableReason);
		Require(replay.materials.size() == 1u, "one material");
		const auto& back = replay.materials.front();
		Require(back.description.materialModel == MaterialModel::OpenPBR, "the OpenPBR model round-trips");
		Require(back.textures[static_cast<size_t>(SceneCacheTextureSlot::CoatWeight)] == 0, "the coat weight slot round-trips");
		Require(back.description.openPBR.transmissionWeight == 0.5f && back.description.openPBR.geometryThinWalled &&
			back.description.openPBR.specularIor == 2.4f, "OpenPBR parameters round-trip");
		const std::string fresh = br::materials::DumpLowering(LowerValid(desc));
		const std::string replayed = br::materials::DumpLowering(LowerValid(back.description));
		Require(fresh == replayed, "a cached glTF material lowers like the live one:\n" + fresh + "\nvs\n" + replayed);

		nlohmann::json old = json;
		old["materialVersion"] = 1u;
		Require(!br::import::SceneCacheFromJson(old).notCacheableReason.empty(), "an older material version loads from its source");
	}

	struct TestCase {
		const char* name;
		void (*fn)();
	};

} // namespace

int main() {
	const TestCase tests[] = {
		{ "GltfDielectric", TestGltfDielectric },
		{ "GltfTexturedMetal", TestGltfTexturedMetal },
		{ "SkyrimColoredF0", TestSkyrimColoredF0 },
		{ "EmissionScaling", TestEmissionScaling },
		{ "TwoSidedCutout", TestTwoSidedCutout },
		{ "CommunityShadersFeatures", TestCommunityShadersFeatures },
		{ "OpenPBRSpecular", TestOpenPBRSpecular },
		{ "CoatLayer", TestCoatLayer },
		{ "FuzzLayer", TestFuzzLayer },
		{ "NormalAndDump", TestNormalAndDump },
		{ "SlabRow", TestSlabRow },
		{ "ManifestRoundTrip", TestManifestRoundTrip },
		{ "SceneCacheRoundTrip", TestSceneCacheRoundTrip },
	};
	int failures = 0;
	for (const TestCase& test : tests) {
		try {
			test.fn();
			std::printf("PASS %s\n", test.name);
		} catch (const std::exception& e) {
			std::printf("FAIL %s: %s\n", test.name, e.what());
			++failures;
		}
	}
	return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
