#include "Integrations/Materials/MaterialDescriptionLowering.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <sstream>
#include <tuple>

#include "BasicRenderer/Assets/Material.h"
#include "BasicRenderer/Assets/MaterialDescription.h"
#include "BasicRenderer/Assets/Texture.h"
#include "SlabCore/SlabKinds.h"

namespace br::materials {

	namespace {

		using slab::kInvalidId;
		using slab::ValueId;

		constexpr double kDefaultDielectricF0 = 0.04;

		class Lowering {
		public:
			explicit Lowering(const MaterialDescription& description) : m_desc(description) {
				const MaterialUvTransform& t = description.uvTransform;
				m_uvTransform.offset[0] = t.offset.x;
				m_uvTransform.offset[1] = t.offset.y;
				m_uvTransform.scale[0] = t.scale.x;
				m_uvTransform.scale[1] = t.scale.y;
				m_uvTransform.rotation = t.rotation;
			}

			MaterialLoweringResult Run();

		private:
			// One binding per distinct (texture, path, usage); sampling the same texture twice reuses it.
			uint32_t Bind(const TextureAndConstant& slot, slab::TextureUsage usage, bool defaultSrgb) {
				const TextureAsset* asset = slot.texture.get();
				const std::string path = asset && !asset->Meta().filePath.empty() ? asset->Meta().filePath : slot.sourcePath;
				const auto key = std::make_tuple(static_cast<const void*>(asset), path, usage);
				if (const auto found = m_bindings.find(key); found != m_bindings.end()) {
					return found->second;
				}
				slab::TextureBinding binding;
				binding.sourcePath = path;
				binding.hostHandle = static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(asset));
				binding.usage = usage;
				const bool srgb = asset ? asset->Meta().preferSRGB : defaultSrgb;
				binding.colorSpace = srgb ? slab::ColorSpace::Srgb : slab::ColorSpace::Linear;
				const uint32_t index = m_b.AddTexture(std::move(binding));
				m_bindings.emplace(key, index);
				return index;
			}

			// RGB of a color slot, or kInvalidId when unbound. Missing channels default to r, g, b.
			ValueId SampleColor(const TextureAndConstant& slot, bool defaultSrgb) {
				if (!HasMaterialTextureBinding(slot)) {
					return kInvalidId;
				}
				const auto channel = [&](size_t i, uint8_t fallback) {
					return static_cast<uint8_t>(i < slot.channels.size() ? (std::min)(slot.channels[i], 3u) : fallback);
				};
				return m_b.Texture(Bind(slot, slab::TextureUsage::Color, defaultSrgb), 3, { channel(0, 0), channel(1, 1), channel(2, 2), 3 },
					slot.uvSetIndex, m_uvTransform);
			}

			// One channel of a slot, or kInvalidId when unbound. The slot's first channel wins; else the fallback.
			ValueId SampleScalar(const TextureAndConstant& slot, uint8_t fallbackChannel, slab::TextureUsage usage = slab::TextureUsage::Scalar) {
				if (!HasMaterialTextureBinding(slot)) {
					return kInvalidId;
				}
				const uint8_t channel = slot.channels.empty() ? fallbackChannel : static_cast<uint8_t>((std::min)(slot.channels[0], 3u));
				return m_b.Texture(Bind(slot, usage, false), 1, { channel, 0, 0, 0 }, slot.uvSetIndex, m_uvTransform);
			}

			// constant * texture, folding when the texture is absent.
			ValueId Scaled(ValueId constant, ValueId texture) {
				return texture == kInvalidId ? constant : m_b.Multiply(constant, texture);
			}

			ValueId Color(double r, double g, double b) { return m_b.Constant(r, g, b); }
			ValueId Color(const DirectX::XMFLOAT3& c, double scale = 1.0) { return m_b.Constant(c.x * scale, c.y * scale, c.z * scale); }

			slab::NormalInput LowerNormal() {
				slab::NormalInput normal;
				const TextureAndConstant& slot = m_desc.normal;
				if (!HasMaterialTextureBinding(slot)) {
					return normal;
				}
				normal.texture = Bind(slot, slab::TextureUsage::Normal, false);
				const std::vector<uint32_t>& ch = slot.channels;
				normal.reconstructZ = ch.size() >= 3 && ch[2] == 4u;
				for (size_t i = 0; i < 3; ++i) {
					const uint32_t c = i < ch.size() ? ch[i] : static_cast<uint32_t>(i);
					normal.channels[i] = static_cast<uint8_t>(c > 3u ? i : c);
				}
				normal.scale = slot.factor.Get();
				normal.invertGreen = m_desc.invertNormalGreen;
				normal.negate = m_desc.negateNormals;
				normal.uvSet = slot.uvSetIndex;
				normal.uvTransform = m_uvTransform;
				normal.space = UsesObjectSpaceNormalMap(m_desc) || (m_desc.brniflyModelSpaceNormals && HasMaterialTextureBinding(slot))
					? slab::NormalSpace::Object
					: slab::NormalSpace::Tangent;
				return normal;
			}

			// Emission: the sampled/legacy emissive when present, else OpenPBR's color * luminance (mirrors
			// ResolveCanonicalOpenPBRSurface).
			ValueId LowerEmission(const OpenPBRMaterialParameters* openPBR) {
				const double factor = m_desc.emissive.factor.Get();
				const DirectX::XMFLOAT4& e = m_desc.emissiveColor;
				const ValueId texture = SampleColor(m_desc.emissive, true);
				const bool legacyNonZero = texture != kInvalidId || (e.x > 0.0f || e.y > 0.0f || e.z > 0.0f);
				if (legacyNonZero && factor > 0.0) {
					return Scaled(m_b.Constant(e.x * factor, e.y * factor, e.z * factor), texture);
				}
				if (openPBR && openPBR->emissionLuminance > 0.0f) {
					return Color(openPBR->emissionColor, openPBR->emissionLuminance);
				}
				return Color(0.0, 0.0, 0.0);
			}

			// Coverage = constant opacity * base color alpha (when textured) * opacity texture alpha (when bound). The
			// eval shader multiplies both texture alphas; the constant is the translator's geometry opacity.
			ValueId LowerCoverage(double constantOpacity) {
				ValueId coverage = m_b.Constant(std::clamp(constantOpacity, 0.0, 1.0));
				coverage = Scaled(coverage, SampleScalar(m_desc.baseColor, 3, slab::TextureUsage::Color));
				coverage = Scaled(coverage, SampleScalar(m_desc.opacity, 3));
				return coverage;
			}

			const MaterialDescription& m_desc;
			slab::SlabGraphBuilder m_b;
			slab::UvTransform m_uvTransform;
			std::map<std::tuple<const void*, std::string, slab::TextureUsage>, uint32_t> m_bindings;
		};

		bool AnyBound(std::initializer_list<const TextureAndConstant*> slots) {
			for (const TextureAndConstant* slot : slots) {
				if (HasMaterialTextureBinding(*slot)) {
					return true;
				}
			}
			return false;
		}

		bool IsDefaultF0(const DirectX::XMFLOAT3& f0) {
			const auto closeTo = [](float v) { return std::abs(v - static_cast<float>(kDefaultDielectricF0)) < 1.0e-6f; };
			return closeTo(f0.x) && closeTo(f0.y) && closeTo(f0.z);
		}

		double IorToF0(double ior) {
			const double safe = (std::max)(ior, 1.0);
			const double f = (safe - 1.0) / (safe + 1.0);
			return f * f;
		}

		MaterialLoweringResult Lowering::Run() {
			MaterialLoweringResult result;
			const bool isOpenPBR = m_desc.materialModel == MaterialModel::OpenPBR;
			const OpenPBRMaterialParameters canonical = BuildCanonicalOpenPBRMaterial(m_desc);
			const OpenPBRTextureBindings& pbrTextures = m_desc.openPBRTextures;

			// A coat and a fuzz are Layers over the base (P3.5, P5b.1); glints are the Glint distribution variant of the base's
			// specular (P5b.2), which material evaluation builds from the description's glint (canonicalSurface.hlsl). Every
			// feature renders on the slab backend: nothing routes to the legacy one.
			const bool coat = (isOpenPBR && canonical.coatWeight > 0.0f) || AnyBound({ &pbrTextures.coatColor, &pbrTextures.coatWeight, &pbrTextures.coatRoughness });
			const bool fuzz = (isOpenPBR && canonical.fuzzWeight > 0.0f) || AnyBound({ &pbrTextures.fuzzColor, &pbrTextures.fuzzWeight, &pbrTextures.fuzzRoughness });
			if (m_desc.glintEnabled) {
				result.reasons |= LoweringReason::HasGlint;
			}
			if (isOpenPBR) {
				result.reasons |= LoweringReason::SourceOpenPBR;
				if (canonical.subsurfaceWeight > 0.0f) {
					result.reasons |= LoweringReason::IgnoredSubsurface;
				}
				if (canonical.transmissionWeight > 0.0f) {
					result.reasons |= LoweringReason::IgnoredTransmission;
				}
				if (canonical.thinFilmWeight > 0.0f) {
					result.reasons |= LoweringReason::IgnoredThinFilm;
				}
				if (canonical.specularRoughnessAnisotropy > 0.0f) {
					result.reasons |= LoweringReason::IgnoredSpecularAnisotropy;
				}
				if (canonical.coatRoughnessAnisotropy > 0.0f && coat) {
					result.reasons |= LoweringReason::IgnoredCoatAnisotropy;
				}
			} else {
				result.reasons |= LoweringReason::SourceLegacyMetallicRoughness;
				if (!IsDefaultF0(m_desc.resolvedSpecularF0)) {
					result.reasons |= LoweringReason::SourceLegacySpecularF0;
				}
			}
			// Base color B, metalness m and roughness r: constant * texture, as the eval shader samples them.
			ValueId baseColor;
			ValueId metalness;
			ValueId roughness;
			ValueId dielectricF0;
			ValueId metalF0Scale;
			if (isOpenPBR) {
				baseColor = Scaled(Color(canonical.baseColor, canonical.baseWeight), SampleColor(m_desc.baseColor, true));
				metalness = Scaled(m_b.Constant(std::clamp<double>(canonical.baseMetalness, 0.0, 1.0)), SampleScalar(m_desc.metallic, 0));
				roughness = Scaled(m_b.Constant(std::clamp<double>(canonical.specularRoughness, 0.0, 1.0)), SampleScalar(m_desc.roughness, 0));
				// OpenPBR dielectric: specular_color * min(F0(ior) * specular_weight, 0.9999) (OpenPBRApplySpecularWeightToIor).
				const double weight = std::clamp<double>(canonical.specularWeight, 0.0, 1.0);
				const double f0 = (std::min)(IorToF0(canonical.specularIor) * weight, 0.9999);
				dielectricF0 = Color(canonical.specularColor, f0);
				// OpenPBR metal: F0 = specular_weight * base_color, with specular_color as an F82 edge tint the Schlick model
				// does not have.
				metalF0Scale = m_b.Constant(weight);
				const DirectX::XMFLOAT3& tint = canonical.specularColor;
				const bool tinted = tint.x != 1.0f || tint.y != 1.0f || tint.z != 1.0f;
				const bool metallic = canonical.baseMetalness > 0.0f || HasMaterialTextureBinding(m_desc.metallic);
				if (tinted && metallic) {
					result.reasons |= LoweringReason::ApproximateF82Tint;
				}
			} else {
				// Legacy metallic/roughness (Slab_Technical_Guide.md §8.1): the translator's base color and factors; the
				// dielectric F0 is the resolved RGB F0 (0.04 unless the source authored it). A metal's F0 is its base color.
				baseColor = Scaled(Color(canonical.baseColor), SampleColor(m_desc.baseColor, true));
				metalness = Scaled(m_b.Constant(canonical.baseMetalness), SampleScalar(m_desc.metallic, 0));
				roughness = Scaled(m_b.Constant(canonical.specularRoughness), SampleScalar(m_desc.roughness, 0));
				dielectricF0 = Color(m_desc.resolvedSpecularF0);
				metalF0Scale = m_b.Constant(1.0);
			}

			slab::SlabDesc slabDesc;
			slabDesc.diffuseAlbedo = m_b.Multiply(baseColor, m_b.OneMinus(metalness));
			slabDesc.f0 = m_b.Lerp(dielectricF0, m_b.Multiply(baseColor, metalF0Scale), metalness);
			// F90 = saturate(50 F0) (SlabF90FromF0, slabLighting.hlsli): 1 for any real interface, 0 for F0 = 0.
			slabDesc.f90 = m_b.Clamp01(m_b.Multiply(slabDesc.f0, m_b.Constant(50.0)));
			slabDesc.roughness = roughness;
			slabDesc.diffuseRoughness = m_b.Constant(isOpenPBR ? std::clamp<double>(canonical.baseDiffuseRoughness, 0.0, 1.0) : 0.0);
			slabDesc.emission = LowerEmission(isOpenPBR ? &canonical : nullptr);
			slabDesc.normal = LowerNormal();
			if (!m_b.IsConstant(slabDesc.emission, 0.0)) {
				result.reasons |= LoweringReason::HasEmission;
			}
			// A registered closure kind (P5b.5): the base keeps its Slab inputs, which the kind's FromBase starts from, and takes
			// the kind and its record from the description's constant parameters.
			if (!m_desc.extensionKind.name.empty()) {
				const slab::ClosureKindModel* kind = slab::FindClosureKind(m_desc.extensionKind.name);
				if (kind != nullptr && slab::IsRegisteredKindId(static_cast<uint32_t>(kind->Id()))) {
					const std::vector<double> parameters(m_desc.extensionKind.parameters.begin(), m_desc.extensionKind.parameters.end());
					slabDesc.kind = kind->Id();
					slabDesc.kindRecord = kind->EncodeRecord(parameters);
					result.reasons |= LoweringReason::HasExtensionKind;
				} else {
					result.reasons |= LoweringReason::UnknownExtensionKind;
				}
			}
			slab::NodeId root = m_b.Slab(slabDesc, m_desc.name.empty() ? "base" : m_desc.name);

			// OpenPBR coat (plan P2.2): a dielectric interface over the base. OpenPBR 1.1 §Coat defines coat_color as
			// T_coat^2, the round trip (in and out) at normal incidence, so one passage is T(1) = sqrt(coat_color).
			// OpenPBR has no physical coat thickness, so the tint is stated for kCoatThicknessMeters and the Layer is that
			// thick; slant paths darken as T(1)^(1/mu_t) each way, mu_t refracted into the coat. coat_darkening is not part of the graph: lighting reads it from the material's OpenPBR row as the dielectric cover's darkening (slabCoverDielectric.hlsli; the graph's composer is the physical 1). Deferred storage
			// keeps the coat as closure 1 (canonicalSurface.hlsl); until closure lighting (Phase 4) the lighting passes
			// light it through the existing coat lobe from that closure.
			if (coat) {
				constexpr double kCoatThicknessMeters = 1.0e-3;
				slab::SlabDesc coatDesc = m_b.DefaultSlabDesc();
				coatDesc.diffuseAlbedo = Color(0.0, 0.0, 0.0);
				const double coatF0 = IorToF0(canonical.coatIor);
				coatDesc.f0 = Color(coatF0, coatF0, coatF0);
				coatDesc.f90 = Color(std::clamp(50.0 * coatF0, 0.0, 1.0), std::clamp(50.0 * coatF0, 0.0, 1.0), std::clamp(50.0 * coatF0, 0.0, 1.0));
				coatDesc.roughness = Scaled(m_b.Constant(std::clamp<double>(canonical.coatRoughness, 0.0, 1.0)), SampleScalar(pbrTextures.coatRoughness, 0));
				coatDesc.mediumTransmittance = m_b.Sqrt(Scaled(Color(canonical.coatColor), SampleColor(pbrTextures.coatColor, true)));
				coatDesc.mediumDistance = m_b.Constant(kCoatThicknessMeters);
				const slab::NodeId coatSlab = m_b.Slab(coatDesc, "coat");
				const ValueId coatWeight = Scaled(m_b.Constant(std::clamp<double>(canonical.coatWeight, 0.0, 1.0)), SampleScalar(pbrTextures.coatWeight, 0));
				root = m_b.Layer(m_b.Weight(coatSlab, coatWeight, "coat weight"), root, m_b.Constant(kCoatThicknessMeters), "coat layer");
			}

			// OpenPBR fuzz (P5b.1): a layer of fibres over everything else, the coat included (OpenPBR 1.1 §Fuzz). Its own
			// reflection is the sheen lobe, and it passes what it does not reflect, untinted; the lighting's Fuzz kinds
			// (SlabKinds.h) model both. It has no thickness: its fibres absorb nothing on the way through.
			if (fuzz) {
				slab::SlabDesc fuzzDesc = m_b.DefaultSlabDesc();
				fuzzDesc.kind = slab::ClosureKind::Fuzz;
				fuzzDesc.diffuseAlbedo = m_b.Clamp01(Scaled(Color(canonical.fuzzColor), SampleColor(pbrTextures.fuzzColor, true)));
				fuzzDesc.roughness = Scaled(m_b.Constant(std::clamp<double>(canonical.fuzzRoughness, 0.0, 1.0)), SampleScalar(pbrTextures.fuzzRoughness, 0));
				const slab::NodeId fuzzSlab = m_b.Slab(fuzzDesc, "fuzz");
				const ValueId fuzzWeight = Scaled(m_b.Constant(std::clamp<double>(canonical.fuzzWeight, 0.0, 1.0)), SampleScalar(pbrTextures.fuzzWeight, 0));
				root = m_b.Layer(m_b.Weight(fuzzSlab, fuzzWeight, "fuzz weight"), root, m_b.Constant(0.0), "fuzz layer");
			}

			// Coverage and visibility: the existing transparency policy decides the alpha mode.
			const TransparencyPick transparency = PickTransparency(m_desc);
			slab::VisibilityPolicy visibility;
			visibility.twoSided = PickDescriptionDoubleSided(m_desc);
			visibility.alphaCutoff = std::clamp<double>(m_desc.alphaCutoff, 0.0, 1.0);
			if (transparency.isTransparent) {
				visibility.alphaMode = transparency.masked ? slab::AlphaMode::Mask : slab::AlphaMode::Blend;
				root = m_b.Weight(root, LowerCoverage(canonical.geometryOpacity), "coverage");
				result.reasons |= LoweringReason::HasCoverage;
			}
			m_b.SetVisibility(visibility);
			m_b.SetRoot(root);

			if (HasMaterialTextureBinding(m_desc.aoMap)) {
				m_b.SetAmbientOcclusion(Scaled(m_b.Constant(std::clamp<double>(m_desc.aoMap.factor.Get(), 0.0, 1.0)), SampleScalar(m_desc.aoMap, 0)));
			}
			m_b.SetSource(m_desc.sourceMaterialIdentity, m_desc.name);
			result.graph = m_b.Build();
			return result;
		}

		constexpr std::pair<uint32_t, const char*> kReasonNames[] = {
			{ LoweringReason::SourceLegacyMetallicRoughness, "source_legacy_metallic_roughness" },
			{ LoweringReason::SourceLegacySpecularF0, "source_legacy_specular_f0" },
			{ LoweringReason::SourceOpenPBR, "source_openpbr" },
			{ LoweringReason::IgnoredSubsurface, "ignored_subsurface" },
			{ LoweringReason::IgnoredTransmission, "ignored_transmission" },
			{ LoweringReason::IgnoredThinFilm, "ignored_thin_film" },
			{ LoweringReason::IgnoredSpecularAnisotropy, "ignored_specular_anisotropy" },
			{ LoweringReason::IgnoredCoatAnisotropy, "ignored_coat_anisotropy" },
			{ LoweringReason::IgnoredCoatDarkening, "ignored_coat_darkening" },
			{ LoweringReason::ApproximateF82Tint, "approximate_f82_tint" },
			{ LoweringReason::HasCoverage, "has_coverage" },
			{ LoweringReason::HasEmission, "has_emission" },
			{ LoweringReason::HasGlint, "has_glint" },
			{ LoweringReason::HasExtensionKind, "has_extension_kind" },
			{ LoweringReason::UnknownExtensionKind, "unknown_extension_kind" },
		};

	} // namespace

	MaterialLoweringResult LowerMaterialDescription(const MaterialDescription& description) {
		return Lowering(description).Run();
	}

	std::string DescribeLoweringReasons(uint32_t reasons) {
		std::string text;
		for (const auto& [bit, name] : kReasonNames) {
			if ((reasons & bit) != 0) {
				text += text.empty() ? "" : " ";
				text += name;
			}
		}
		return text;
	}

	std::string DumpLowering(const MaterialLoweringResult& result) {
		std::ostringstream out;
		out << "reasons " << DescribeLoweringReasons(result.reasons) << "\n";
		out << slab::DumpGraph(result.graph);
		return out.str();
	}

} // namespace br::materials
