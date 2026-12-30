#include "Assets/Textures/Streaming/TextureStreamingManager.h"
#include "Integrations/Materials/Store/MaterialManager.h"
#include "Assets/Textures/TextureFactory.h"
#include "Assets/Textures/Streaming/MaterialTextureTransferService.h"
#include "Runtime/Resources/ResourceManager.h"

#include "Integrations/Materials/Store/MaterialOwnershipGuards.h"
#include "../generated/BuiltinResources.h"
#include <BasicRenderer/Streaming/TaskScheduler.h>
#include "BasicRenderer/Assets/MaterialTextureStreaming.h"
#include "Runtime/GraphIntegration/Resolvers/ResourceGroupResolver.h"
#include "Resources/DynamicResource.h"
#include "Render/MemoryIntrospectionAPI.h"
#include "Integrations/Materials/Store/MaterialStateArtifacts.h"
#include <BasicRenderer/Streaming/PublishedRendererState.h>
#include <BasicRenderer/Streaming/RendererStateRequestService.h>
#include <BasicRenderer/Streaming/VersionedGpuBuffer.h>
#include "Utilities/Utilities.h"
#include "Runtime/Publication/BrModulePublicationService.h"
#include <ORGMaterials/MaterialsModule.h>
#include <ORGModuleServices/PathText.h>
#include "Assets/Textures/Streaming/TextureBindingArtifacts.h"
#include "BasicRenderer/Pipeline/RasterBucketFlags.h"
#include <BasicRenderer/Diagnostics/ReadbackCaptures.h>
#include "Render/Runtime/IUploadService.h"
#include "Render/Runtime/IDescriptorService.h"
#include "Runtime/Settings/RendererSettingsHelpers.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <limits>
#include <stdexcept>
#include <string>
#include <unordered_set>

#include <BasicTelemetry/Tracy.h>
#include <ORGMaterials/Materials.h>
#include <ORGMaterials/Graph/MaterialCompiler.h>
#include <ORGMaterials/Graph/MaterialCoverage.h>
#include <ORGMaterials/Graph/MaterialLibrary.h>
#include <ORGMaterials/Graph/MaterialProviders.h>
#include <ORGMaterials/Graph/MaterialRow.h>
#include "Integrations/Materials/MaterialDescriptionGraph.h"
#include "BasicRenderer/Assets/MaterialCoverage.h"
#include "Integrations/Materials/Store/MaterialCoverageRow.h"
#include "Integrations/Materials/Evaluation/BrMaterialEvaluation.h"
#include "BasicRenderer/Assets/Material.h"


namespace {
	// A Skyrim source's normal map (OP11.2b): its block's normal read's asset, the texture whose real format sets the decode (D38).
	std::shared_ptr<TextureAsset> SourceNormalTexture(const MaterialGraphSource* source) {
		if (!source || (source->kind != MaterialGraphSourceKind::Skyrim && source->kind != MaterialGraphSourceKind::Gltf)) return nullptr;
		const org::materials::graph::library::TextureSlot& slot =
			source->kind == MaterialGraphSourceKind::Skyrim ? source->skyrim.surface.normal.texture : source->gltf.normal.texture;
		if (!slot.Present()) return nullptr;
		const auto found = source->textures.find(slot.file);
		return found != source->textures.end() ? found->second : nullptr;
	}
}

namespace {
	// Whether a bound program's raster key replaces its material's (OP6.5; MaterialManager::UpdateRowRasterKeys): not a blended,
	// displacing or programmable-coverage program, which draw in buckets of their own (forward, Reyes, coverage).
	bool BrProgramKeyEligible(const org::materials::graph::Program& program) {
		if (program.alphaMode == org::materials::graph::AlphaMode::Blend) return false;
		if (program.alphaMode == org::materials::graph::AlphaMode::Mask && program.coverage.cls == org::materials::graph::CoverageClass::Programmable) return false;
		const org::materials::graph::ProgramSlice* displacement = program.FindSlice("displacement");
		return !(displacement && displacement->present);
	}

	constexpr uint32_t kTextureStreamingFlagEligible = 1u << 0;
	constexpr uint32_t kTextureStreamingFlagEnabled = 1u << 1;
	constexpr uint32_t kTextureStreamingFeedbackUnused = 0xffffffffu;
	constexpr std::string_view kTextureStreamingFeedbackReadbackAnchorPass = "MenuRenderPass";
	constexpr bool kEnableMaterialStateGraph = true;

	const std::string& MaterialTextureTraceFilter() {
		static const std::string filter = [] {
			std::string result = br::runtime::renderer_settings::ReadEnvironmentString("SARP_MATERIAL_TEXTURE_TRACE_FILTER").value_or(std::string{});
			std::ranges::transform(result, result.begin(), [](unsigned char ch) {
				return static_cast<char>(std::tolower(ch));
			});
			return result;
		}();
		return filter;
	}

	bool ShouldTraceMaterialTexture(std::string_view identifier) {
		const auto& filter = MaterialTextureTraceFilter();
		if (filter.empty() || identifier.empty()) {
			return false;
		}
		std::string normalized(identifier);
		std::ranges::transform(normalized, normalized.begin(), [](unsigned char ch) {
			return static_cast<char>(std::tolower(ch));
		});
		return normalized.find(filter) != std::string::npos;
	}

	const std::wstring& MaterialTextureReadbackPath() {
		static const std::wstring path = [] {
			wchar_t* value = nullptr;
			size_t valueLength = 0;
			if (_wdupenv_s(&value, &valueLength, L"SARP_MATERIAL_TEXTURE_READBACK_PATH") != 0 ||
				value == nullptr) {
				std::free(value);
				return std::wstring{};
			}
			std::wstring result(value);
			std::free(value);
			return result;
		}();
		return path;
	}

	const std::wstring& MaterialTextureLateReadbackPath() {
		static const std::wstring path = [] {
			wchar_t* value = nullptr;
			size_t valueLength = 0;
			if (_wdupenv_s(&value, &valueLength, L"SARP_MATERIAL_TEXTURE_LATE_READBACK_PATH") != 0 ||
				value == nullptr) {
				std::free(value);
				return std::wstring{};
			}
			std::wstring result(value);
			std::free(value);
			return result;
		}();
		return path;
	}

	uint64_t ComputeTextureResidentBytes(const org::TextureDescription& desc) {
		uint64_t totalBytes = 0;
		for (const org::ImageDimensions& dims : desc.imageDimensions) {
			totalBytes += dims.slicePitch;
		}
		return totalBytes;
	}

	TextureStreamingGPUInfo BuildTextureStreamingGPUInfo(const TextureAsset& texture) {
		const TextureStreamingState& state = texture.GetStreamingState();
		TextureStreamingGPUInfo info = {};
		if (state.eligible) {
			info.flags |= kTextureStreamingFlagEligible;
		}
		if (state.enabled) {
			info.flags |= kTextureStreamingFlagEnabled;
		}
		info.totalMipCount = state.residency.totalMipCount;
		info.residentTopMip = state.residency.residentTopMip;
		info.residentMipCount = state.residency.residentMipCount;
		info.fullWidth = texture.GetFullMip0Width();
		info.fullHeight = texture.GetFullMip0Height();
		info.requestedTopMip = state.requestedTopMip;
		info.pendingTopMip = state.pendingTopMip;
		info.bindingRevisionLo = static_cast<uint32_t>(state.bindingRevision & 0xffffffffull);
		info.bindingRevisionHi = static_cast<uint32_t>(state.bindingRevision >> 32u);
		return info;
	}

	// The material's binding entries beyond the host row's textures, unsorted (P3.3): the OpenPBR coat/fuzz textures, then the
	// program textures (MaterialDescription::additionalTextures). A texture without a published image binds the white fallback.
	// Kept on the CPU (stage 14e: no GPU span table): coverage rows resolve a program read's texture through them, texture
	// streaming's feedback names their textures, and a change to them republishes the row.
	std::vector<::org::materials::MaterialBindingSpanEntry> BuildMaterialBindingEntries(
		const Material& material,
		org::runtime::IDescriptorService& descriptorService,
		const MaterialTextureFallbacks& fallbacks) {
		using ::org::materials::MaterialBindingRole;
		using ::org::materials::MaterialBindingSpanEntry;
		using ::org::materials::PackMaterialBindingRole;
		constexpr uint32_t kInvalidDescriptor = std::numeric_limits<uint32_t>::max();
		std::vector<MaterialBindingSpanEntry> entries;
		const auto boundIndex = [&](const std::shared_ptr<org::PixelBuffer>& image) {
			if (image) return image->GetSRVInfo(0).slot.index;
			if (fallbacks.white == MaterialTextureFallbacks::kUnset) {
				throw std::logic_error("MaterialManager: an OpenPBR texture has no image, and no fallback textures exist");
			}
			return fallbacks.white;
		};
		// A color texture packs up to four channels, a scalar one its first (the rest keep the identity).
		const auto addRow = [&](MaterialBindingRole role, const TextureAndConstant& binding, bool color) {
			if (!binding.texture) return;
			const uint32_t textureIndex = boundIndex(binding.texture->ImagePtr());
			const uint32_t samplerIndex = binding.texture->SamplerDescriptorIndex(descriptorService);
			if (textureIndex == kInvalidDescriptor || samplerIndex == kInvalidDescriptor) return;
			uint32_t channels[4] = { 0u, 1u, 2u, 3u };
			const size_t used = color ? (std::min<size_t>)(binding.channels.size(), 4u) : (std::min<size_t>)(binding.channels.size(), 1u);
			for (size_t i = 0; i < used; ++i) channels[i] = binding.channels[i];
			entries.push_back({ textureIndex, samplerIndex,
				IsMaterialTextureStreamingEnabledSetting() ? binding.texture->GetStreamingTextureID() : 0u,
				PackMaterialBindingRole(static_cast<uint32_t>(role), binding.uvSetIndex,
					::org::materials::PackMaterialBindingChannels(std::span<const uint32_t>(channels, color ? 4u : 1u))) });
		};
		const OpenPBRTextureBindings& textures = material.GetOpenPBRTextures();
		addRow(MaterialBindingRole::CoatColor, textures.coatColor, true);
		addRow(MaterialBindingRole::CoatWeight, textures.coatWeight, false);
		addRow(MaterialBindingRole::CoatRoughness, textures.coatRoughness, false);
		addRow(MaterialBindingRole::FuzzColor, textures.fuzzColor, true);
		addRow(MaterialBindingRole::FuzzWeight, textures.fuzzWeight, false);
		addRow(MaterialBindingRole::FuzzRoughness, textures.fuzzRoughness, false);
		for (const auto& additional : material.GetAdditionalTextures()) {
			const auto& binding = additional.binding;
			if (!binding.texture) continue;
			if (additional.role < ::org::materials::kMaterialBindingRoleFirstAdditional ||
				additional.role >= ::org::materials::kMaterialBindingRoleCount) {
				spdlog::warn("MaterialManager: material '{}' binds a program texture at role {}, outside [{}, {}); dropped",
					material.GetName(), additional.role, ::org::materials::kMaterialBindingRoleFirstAdditional,
					::org::materials::kMaterialBindingRoleCount);
				continue;
			}
			const auto image = binding.texture->ImagePtr();
			if (!image && fallbacks.white == MaterialTextureFallbacks::kUnset) {
				throw std::logic_error("MaterialManager: a program texture has no image, and no fallback textures exist");
			}
			entries.push_back({ image ? image->GetSRVInfo(0).slot.index : fallbacks.white,
				binding.texture->SamplerDescriptorIndex(descriptorService),
				IsMaterialTextureStreamingEnabledSetting() ? binding.texture->GetStreamingTextureID() : 0u,
				PackMaterialBindingRole(additional.role, binding.uvSetIndex,
					::org::materials::PackMaterialBindingChannels(binding.channels)) });
		}
		return entries;
	}

	// The material's data with the record flags a program's pixel stores besides the surface's (MakePerMaterialCB folds them
	// into the host row's recordFlags): metallic workflow (bit 8), coat (9), fuzz (10), glint (12), as the fixed writer
	// (deleted in stage 14d) stored them, from the material's factors; a graph-sourced row's from its source
	// (Material::GraphRecordFlags, CS1b). Terrain's vary by pixel: its surface node sets them (TerrainHost/terrain_material_nodes.hlsli,
	// OP7.2), so its row carries none.
	MaterialData CaptureMaterialData(const Material& material) {
		MaterialData data = material.GetData();
		const OpenPBRMaterialParameters& openPbr = material.GetOpenPBRMaterial();
		data.programRecordFlags = (data.metallicFactor > 0.0f ? (1u << 8u) : 0u) | (openPbr.coatWeight > 0.0f ? (1u << 9u) : 0u) |
			(openPbr.fuzzWeight > 0.0f ? (1u << 10u) : 0u) | (data.glintEnabled != 0u ? (1u << 12u) : 0u);
		if (const std::optional<uint32_t> graph = material.GraphRecordFlags()) data.programRecordFlags = *graph;
		if ((data.materialFlags & MaterialFlags::MATERIAL_TERRAIN) != 0u) data.programRecordFlags = 0u;
		return data;
	}

	std::vector<std::shared_ptr<org::Resource>> CollectMaterialTextureResources(const Material& material) {
		std::vector<std::shared_ptr<org::Resource>> textures;
		std::unordered_set<uint64_t> seenResourceIds;

		material.ForEachReferencedTexture([&](const std::shared_ptr<TextureAsset>& texture) {
			std::shared_ptr<org::Resource> image = texture ? texture->ImagePtr() : nullptr;
			if (!image) {
				return;
			}

			if (seenResourceIds.insert(image->GetGlobalResourceID()).second) {
				textures.push_back(std::move(image));
			}
		});

		return textures;
	}

	std::vector<std::shared_ptr<TextureAsset>> CollectMaterialTextureAssets(const Material& material) {
		std::vector<std::shared_ptr<TextureAsset>> textures;
		std::unordered_set<uint32_t> seenStreamingIds;
		// BR_TEST_REYES_ANY_HEIGHT's atlas is the material's own height map, streamed like any other texture.
		const auto externallyStreamedHeightAtlas = material.IsObjectReyesAtlasHeightMaterial() && !TestReyesAnyHeight()
			? material.GetHeightMapTexture()
			: nullptr;
		material.ForEachReferencedTexture([&](const std::shared_ptr<TextureAsset>& texture) {
			if (!texture || texture == externallyStreamedHeightAtlas) {
				return;
			}

			const uint32_t streamingTextureID = texture->GetStreamingTextureID();
			if (streamingTextureID != 0u && !seenStreamingIds.insert(streamingTextureID).second) {
				return;
			}

			textures.push_back(texture);
		});
		return textures;
	}

	template <typename T>
	bool BytewiseEqual(const T& lhs, const T& rhs) {
		return std::memcmp(&lhs, &rhs, sizeof(T)) == 0;
	}
}

// See MaterialOwnershipGuards.h for the two rules these enforce.
using MaterialAcceptanceScope = br::materials::AcceptanceScope;
using RegistryLock = br::materials::RegistryLock;

namespace {
	bool OnMaterialAcceptanceDomain() { return br::materials::OnMaterialAcceptance(); }

	void AssertOnMaterialAcceptance(const char* what) {
		br::materials::RequireAcceptanceDomain(what);
	}
}

void MaterialManager::PostMaterialMutation(std::function<void()> mutation) {
	if (!mutation) return;
	// Applied in post order at the head of the next acceptance task, so a
	// producer's mutations land in the order it issued them.
	m_postedMaterialMutations.push(std::move(mutation));
	ScheduleDirtyMaterialFlush();
}

void MaterialManager::DrainPostedMaterialMutations() {
	AssertOnMaterialAcceptance("DrainPostedMaterialMutations");
	// Must be called only from an acceptance task entry point, never while
	// m_registryMutex is held: the mutations below take that lock themselves
	// (a posted first use flushes the material, which allocates a slot).
	br::materials::RequireRegistryLockNotHeld(
		"posted material mutations drained while the registry lock is held");
	//
	// Signature resets first: a slot the registry just recycled must read as
	// having no uploaded row before any dirty material that now owns it is
	// flushed.
	DrainSlotSignatureResets();
	std::function<void()> mutation;
	while (m_postedMaterialMutations.try_pop(mutation)) {
		if (mutation) mutation();
	}
}

void MaterialManager::DrainSlotSignatureResets() {
	unsigned int slot = 0;
	while (m_slotsNeedingSignatureReset.try_pop(slot)) {
		if (slot >= m_materialUploadSignatures.size()) {
			m_materialUploadSignatures.resize(static_cast<std::size_t>(slot) + 1u);
		}
		m_materialUploadSignatures[slot].valid = false;
		if (slot < m_slotCoverage.size()) m_slotCoverage[slot] = {};
		if (slot >= m_journaledMaterialRows) JournalMaterialRow(slot);
	}
}

// TODO: Use LazyDynamicStructuredBuffer and active indices buffer like draw calls? Would reduce number of no-op indirect arguments
MaterialManager::MaterialManager() {
	m_snapshotCommitScope = TaskSchedulerManager::GetInstance().CreateScope(
		"MaterialManager::SnapshotCommit");
	// A provider registered after rows compiled (OP8.2): the rows that left its name unbound recompile, on the acceptance domain.
	m_providerListener = ::org::materials::Providers().Listen([this](const std::vector<std::string>& names) {
		PostMaterialMutation([this, names] { RecompileForProviders(names); });
	});
	auto& rm = ::ResourceManager::GetInstance();

	m_materialBufferCapacity = kInitialMaterialBufferCapacity;
	m_materialBaseJournal.Initialize({}, 0, m_materialBufferCapacity);
	m_materialCoverageJournal.Initialize({}, 0, m_materialBufferCapacity);
	// The tables' stand-ins before the first material state: one element each, never resized or written.
	auto startupBase = CreateIndexedStructuredBuffer(1, sizeof(PerMaterialCB), true);
	auto startupCoverage = CreateIndexedStructuredBuffer(1, sizeof(PerMaterialCoverageCB), true);
	m_textureStreamingManager = TextureStreamingManager::CreateUnique();
	org::memory::SetResourceUsageHint(*startupBase, "Material startup fallback");
	org::memory::SetResourceUsageHint(*startupCoverage, "Material startup fallback");

	// The classification buffers (pixel counts, offsets, write cursors, record bases, block sums, commands, per classification) are
	// the materials module's (SetMaterialsModule).
	// The program table (the program bins, their storage and the row records) is made with the materials module, whose
	// program storage it fills (SetMaterialsModule).
	m_materialStartupFallbacks = {
		std::shared_ptr<org::Resource>(startupBase),
		std::shared_ptr<org::Resource>(startupCoverage)
	};
	m_materialStartupFallbacks[0]->SetName("StartupFallback::PerMaterialDataBuffer");
	m_materialStartupFallbacks[1]->SetName("StartupFallback::PerMaterialCoverageBuffer");
	const auto publishedSource = br::render::PublishedStateSource::ProcessSource();
	const auto makeMaterialResolver = [&](std::uint64_t variant,
		const std::shared_ptr<org::Resource>& fallback) {
		return std::make_shared<PublishedStateResourceResolver>(publishedSource,
			br::render::PublishedResourceKey{
				br::render::PublishedFragmentKind::Materials,
				br::render::PublishedResourceUsage::ShaderResource, 0, 0, variant },
			fallback, true);
	};
	m_materialTableResolvers = {
		makeMaterialResolver(br::render::kMaterialBaseTableVariant, m_materialStartupFallbacks[0]),
		makeMaterialResolver(br::render::kMaterialCoverageTableVariant, m_materialStartupFallbacks[1])
	};
	m_resolvers[Builtin::PerMaterialDataBuffer] = m_materialTableResolvers[0];
	m_resolvers[kPerMaterialCoverageBuffer] = m_materialTableResolvers[1];

	// The first material state is committed once the materials module is set (SetMaterialsModule): its classification buffers
	// must hold the bins a state lists.
}

MaterialManager::~MaterialManager() {
	if (m_providerListener != 0u) ::org::materials::Providers().Unlisten(m_providerListener);
	m_reservationLifetime.reset();
	if (m_snapshotCommitScope.Valid()) m_snapshotCommitScope.CancelAndWait();
	if (m_rayTranslucentRows != 0) br::render::AddBrMaterialRayTranslucentRows(-m_rayTranslucentRows);
}

void MaterialManager::AcknowledgePublishedTextureImageTable(
	const std::shared_ptr<const br::render::PublishedRendererState>& published) {
	if (m_textureStreamingManager)
		m_textureStreamingManager->AcknowledgePublishedImageTable(published);
}

void MaterialManager::BeginTextureStreamingFeedbackFrame(uint64_t frameIndex) {
	(void)frameIndex;
}
void MaterialManager::InitializeTextureStreaming(TextureFactory& textureFactory, uint32_t framesInFlight) {
	m_textureFactory = &textureFactory;
	if (m_textureStreamingManager) {
		m_textureStreamingManager->Initialize(textureFactory, framesInFlight);
	}
	// After the streaming manager, which attaches the material transfer service the fallbacks upload through.
	CreateTextureFallbacks(textureFactory);
}
void MaterialManager::ShutdownTextureStreaming() {
	if (m_textureStreamingManager) {
		m_textureStreamingManager->Shutdown();
	}
}
void MaterialManager::StopAcceptance() {
	try {
		if (m_snapshotCommitScope.Valid()) m_snapshotCommitScope.CancelAndWait();
	} catch (const std::exception& error) {
		spdlog::error("MaterialManager: an acceptance task failed: {}", error.what());
	}
	m_rendererStateRequests = nullptr;
}
void MaterialManager::SubmitTextureStreamingFeedbackReadback(org::ExternalClient& client, uint32_t queueSlot) {
	if (!m_textureStreamingManager || m_textureStreamingFeedbackSuppressed) return;
	m_textureStreamingManager->SubmitTextureStreamingFeedbackReadback(client, queueSlot);
}

MaterialTextureStreamingStats MaterialManager::GetMaterialTextureStreamingStats() const {
	if (!m_textureStreamingManager) return {};
	// Called twice per frame from the render thread for the debug menu. Walking
	// every tracked material texture took milliseconds during streaming, so the
	// walk runs on the material acceptance task and this returns the latest
	// completed result (at most one refresh behind).
	const auto published = m_textureStreamingManager->PublishedStatsSequence();
	MaterialTextureStreamingStats stats;
	bool stale = false;
	{
		std::lock_guard lock(m_streamingStatsMutex);
		stale = !m_cachedStreamingStatsValid ||
			m_cachedStreamingStatsTrackedRevision != m_trackedTexturesRevision.load(std::memory_order_acquire) ||
			m_cachedStreamingStatsPublishedSequence != published;
		stats = m_cachedStreamingStats;
	}
	if (stale) ScheduleStreamingStatsRefresh();
	return stats;
}

void MaterialManager::ScheduleStreamingStatsRefresh() const {
	// Runs on the serial acceptance lane, where it delays material admission, and the
	// caller asks twice per frame. Readers already accept a result one refresh behind.
	const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
	const auto interval = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
		std::chrono::milliseconds(100)).count();
	if (now - m_lastStreamingStatsRefresh.load(std::memory_order_relaxed) < interval) return;
	bool expected = false;
	if (!m_streamingStatsRefreshScheduled.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) return;
	auto* self = const_cast<MaterialManager*>(this);
	const bool submitted = m_snapshotCommitScope.Valid() &&
		TaskSchedulerManager::GetInstance().Submit(
			m_snapshotCommitScope, TaskLane::Streaming, TaskDomain::MaterialAcceptance,
			"MaterialManager::RefreshStreamingStats",
			[self](const br::TaskContext& context) {
				MaterialAcceptanceScope acceptance;
				self->m_streamingStatsRefreshScheduled.store(false, std::memory_order_release);
				self->m_lastStreamingStatsRefresh.store(
					std::chrono::steady_clock::now().time_since_epoch().count(), std::memory_order_relaxed);
				if (context.StopRequested() || !self->m_textureStreamingManager) return;
				BT_ZONE_SCOPE("MaterialManager::RefreshStreamingStats");
				self->DrainPostedMaterialMutations();
				const auto trackedRevision = self->m_trackedTexturesRevision.load(std::memory_order_acquire);
				// m_trackedMaterialTextures is authoring state owned by this
				// domain, so collecting from it needs no lock.
				auto resources = self->CollectActiveMaterialTextureResources();
				uint64_t sequence = 0;
				auto stats = self->m_textureStreamingManager->GetTextureStreamingStats(resources, &sequence);
				std::lock_guard lock(self->m_streamingStatsMutex);
				self->m_cachedStreamingStats = std::move(stats);
				self->m_cachedStreamingStatsTrackedRevision = trackedRevision;
				self->m_cachedStreamingStatsPublishedSequence = sequence;
				self->m_cachedStreamingStatsValid = true;
			});
	if (!submitted) m_streamingStatsRefreshScheduled.store(false, std::memory_order_release);
}

void MaterialManager::MarkMaterialDirty(Material& material) {
	const uint32_t materialID = material.GetMaterialID();
	if (OnMaterialAcceptanceDomain()) {
		if (m_dirtyMaterialIDSet.insert(materialID).second) {
			m_dirtyMaterialIDs.push_back(materialID);
		}
		ScheduleDirtyMaterialFlush();
		return;
	}
	PostMaterialMutation([this, materialID] {
		if (m_dirtyMaterialIDSet.insert(materialID).second) {
			m_dirtyMaterialIDs.push_back(materialID);
		}
	});
}

void MaterialManager::EditMaterialBaseColor(std::string name, DirectX::XMFLOAT3 color, std::function<void(std::size_t)> done) {
	PostMaterialMutation([this, name = std::move(name), color, done = std::move(done)] {
		std::size_t edited = 0;
		for (const auto& [materialID, material] : m_activeMaterialsByID) {
			if (!material || material->GetName() != name) continue;
			material->SetBaseColor(color);
			if (m_dirtyMaterialIDSet.insert(materialID).second) {
				m_dirtyMaterialIDs.push_back(materialID);
			}
			++edited;
		}
		if (done) done(edited);
	});
}

void MaterialManager::BindMaterialProgram(br::render::MaterialProgramBinding binding, std::function<void(std::string)> done) {
	// A baked coverage mask (OP6.2b) uploads first; the binding waits for it (ProcessPendingMaterialUpdates).
	if (binding.coverageMask && binding.coverageMask->ok && binding.program && binding.program->alphaMode == org::materials::graph::AlphaMode::Mask) {
		if (auto mask = CreateCoverageMaskTexture(*binding.coverageMask, binding.material)) {
			std::lock_guard lock(m_maskedBindMutex);
			m_maskedBindsWaiting.push_back({ std::move(binding), std::move(mask), std::move(done) });
			return;
		}
	}
	PostMaterialMutation([this, binding = std::move(binding), done = std::move(done)] { ApplyMaterialProgramBind(binding, nullptr, done); });
}

std::shared_ptr<TextureAsset> MaterialManager::CreateCoverageMaskTexture(const org::materials::graph::CoverageMask& mask, const std::string& name) {
	if (!m_textureFactory || !m_textureFactory->GetMaterialTextureTransferService() || mask.texels.size() != size_t(mask.width) * mask.height)
		return nullptr;
	// One level, R8: the alpha test reads the red channel with the mask's address mode (BakeCoverageMask's SampleCoverageMask).
	org::TextureDescription desc;
	desc.contentLifetime = rhi::ContentLifetime::Persistent;
	desc.channels = 1;
	desc.format = rhi::Format::R8_UNorm;
	desc.hasSRV = true;
	desc.generateMipMaps = false;
	desc.imageDimensions.push_back({ mask.width, mask.height, mask.width, static_cast<uint64_t>(mask.width) * mask.height });
	auto bytes = std::make_shared<std::vector<uint8_t>>(mask.texels);
	const std::string label = "Coverage mask '" + name + "'";
	auto image = m_textureFactory->CreateMaterialResidentPixelBuffer(std::move(desc), TextureFactory::TextureInitialData::FromBytes({ std::move(bytes) }), label, 1u);
	static const std::shared_ptr<org::Sampler> clamp = [] {
		rhi::SamplerDesc d{};
		d.minFilter = d.magFilter = rhi::Filter::Linear;
		d.mipFilter = rhi::MipFilter::Linear;
		d.addressU = d.addressV = d.addressW = rhi::AddressMode::Clamp;
		d.maxLod = (std::numeric_limits<float>::max)();
		d.maxAnisotropy = 1;
		d.compareOp = rhi::CompareOp::Always;
		d.reduction = rhi::ReductionMode::Standard;
		d.borderPreset = rhi::BorderPreset::TransparentBlack;
		return org::Sampler::CreateSampler(d);
	}();
	return TextureAsset::CreateFromImage(std::move(image), mask.wrap ? org::Sampler::GetDefaultSampler() : clamp, label);
}

void MaterialManager::ApplyMaterialProgramBind(const br::render::MaterialProgramBinding& binding, const std::shared_ptr<TextureAsset>& mask,
	const std::function<void(std::string)>& done) {
	std::vector<uint32_t> rows;
	std::vector<uint32_t> maskedOpaque; // the rows of alpha-tested materials an opaque program binds, and whether each is two-sided
	std::vector<bool> maskedTwoSided;
	uint32_t otherPhases = 0;           // rows whose material draws in the other phases: blended or not, against the program
	const auto alphaMode = binding.program ? binding.program->alphaMode : org::materials::graph::AlphaMode::Opaque;
	for (const auto& [materialID, material] : m_activeMaterialsByID) {
		if (!material || material->GetName() != binding.material) continue;
		const uint32_t row = GetMaterialSlot(materialID);
		rows.push_back(row);
		const TechniqueDescriptor& technique = material->Technique();
		if (technique.alphaBlend != (alphaMode == org::materials::graph::AlphaMode::Blend)) ++otherPhases;
		if (technique.alphaTest && alphaMode == org::materials::graph::AlphaMode::Opaque) {
			maskedOpaque.push_back(row);
			maskedTwoSided.push_back((technique.rasterFlags & MaterialRasterFlagsDoubleSided) != 0u);
		}
	}
	std::string error = m_programTable ? m_programTable->Bind(binding, rows) : std::string("no program table");
	// The phases a mesh draws in are its material's, chosen when the scene registered it: a program cannot move it between the
	// visibility buffer and the transparent passes.
	if (error.empty() && otherPhases != 0u)
		spdlog::warn("Material programs: '{}' keeps its phases on {} row(s): the program is {} and the material is not. Bind it to a material "
			"of its alpha mode to draw it as it should", binding.material, otherPhases,
			alphaMode == org::materials::graph::AlphaMode::Blend ? "blended" : "opaque or masked");
	// The coverage: a baked mask's row (classes 1 and 2, OP6.2b), as scripted bindings name procedural textures the alpha tests
	// cannot read (Materials_Cutover.md stage 10); none for an opaque program; else the material's own row, an error for a class
	// that bakes.
	SlotCoverage coverage;
	if (error.empty() && mask) {
		coverage.bound = true;
		coverage.row = binding.coverageMask->row;
		coverage.textures[0] = mask;
		coverage.mask = true;
		coverage.alphaTest = true;
		coverage.twoSided = binding.program->twoSided;
		coverage.keyEligible = BrProgramKeyEligible(*binding.program);
		m_contentProgramStats.coverageMasks += static_cast<uint32_t>(rows.size());
		spdlog::info("Material programs: '{}' coverage is a baked mask ({}x{}, {}, UV set {}, cutoff {}) on {} row(s)", binding.material,
			binding.coverageMask->width, binding.coverageMask->height, binding.coverageMask->wrap ? "wrap" : "clamp", coverage.row.uvSet,
			coverage.row.cutoff, rows.size());
	} else if (error.empty() && binding.program && binding.program->alphaMode == org::materials::graph::AlphaMode::Mask &&
		(binding.program->coverage.cls == org::materials::graph::CoverageClass::Canonical ||
			binding.program->coverage.cls == org::materials::graph::CoverageClass::Bakeable)) {
		m_contentProgramStats.coverageMasksMissing += static_cast<uint32_t>(rows.size());
		spdlog::error("Material programs: '{}' has class {} coverage and no baked mask ({}); its alpha tests keep the material's row",
			binding.material, static_cast<uint32_t>(binding.program->coverage.cls), binding.coverageMask ? binding.coverageMask->reason : std::string("the binding carries none"));
	}
	coverage.programmable = error.empty() && !mask && binding.program && binding.program->alphaMode == org::materials::graph::AlphaMode::Mask &&
		binding.program->coverage.cls == org::materials::graph::CoverageClass::Programmable;
	if (error.empty()) coverage.rayThrough = binding.rayThrough;
	for (const uint32_t row : rows) SetSlotCoverage(row, coverage);
	// An opaque program on an alpha-tested material: its rows test nothing, in the rasters (its raster key) and in rays, so the
	// material's mask cuts no holes in it. The sides stay the material's.
	if (error.empty() && binding.program) {
		for (std::size_t i = 0; i < maskedOpaque.size(); ++i) {
			SlotCoverage opaque;
			opaque.bound = true;
			opaque.twoSided = maskedTwoSided[i];
			opaque.keyEligible = BrProgramKeyEligible(*binding.program);
			SetSlotCoverage(maskedOpaque[i], std::move(opaque));
		}
	}
	if (done) done(std::move(error));
}

void MaterialManager::UnbindContentPrograms(std::string name, std::function<void(std::size_t)> done) {
	PostMaterialMutation([this, name = std::move(name), done = std::move(done)] {
		std::size_t unbound = 0;
		for (const auto& [materialID, material] : m_activeMaterialsByID) {
			if (!material || (name != "*" && material->GetName() != name)) continue;
			if (m_programTable) m_programTable->UnbindRow(GetMaterialSlot(materialID));
			SetSlotCoverage(GetMaterialSlot(materialID), {});
			++unbound;
		}
		if (done) done(unbound);
	});
}

void MaterialManager::SetDynamicMaterialValue(std::string name, std::string slot, std::optional<std::array<float, 4>> value,
	std::function<void(std::size_t)> done) {
	if (!slot.starts_with("material.")) slot = "material." + slot;
	PostMaterialMutation([this, name = std::move(name), slot = std::move(slot), value, done = std::move(done)] {
		std::size_t changed = 0;
		for (const auto& [materialID, material] : m_activeMaterialsByID) {
			if (!material || (name != "*" && material->GetName() != name)) continue;
			if (m_programTable) m_programTable->SetDynamicValue(GetMaterialSlot(materialID), slot, value);
			++changed;
		}
		if (done) done(changed);
	});
}

void MaterialManager::SetInstanceMaterialValue(std::vector<uint64_t> objectIds, std::string slot, std::optional<std::array<float, 4>> value,
	std::function<void(std::size_t)> done) {
	if (!slot.starts_with("instance.")) slot = "instance." + slot;
	PostMaterialMutation([this, objectIds = std::move(objectIds), slot = std::move(slot), value, done = std::move(done)] {
		if (m_programTable) {
			for (const uint64_t objectId : objectIds) m_programTable->SetInstanceValue(objectId, slot, value);
		}
		if (done) done(m_programTable ? objectIds.size() : 0u);
	});
}

void MaterialManager::SetInstanceMaterialOverlay(std::vector<std::pair<uint64_t, std::vector<uint32_t>>> objects,
	std::shared_ptr<const ::org::materials::OverlayBinding> binding, std::function<void(std::size_t)> done) {
	PostMaterialMutation([this, objects = std::move(objects), binding = std::move(binding), done = std::move(done)] {
		std::size_t changed = 0;
		if (m_programTable) {
			for (const auto& [objectId, materialIds] : objects) {
				changed += m_programTable->SetInstanceOverlay(objectId, binding.get(), materialIds) ? 1u : 0u;
			}
		}
		if (done) done(changed);
	});
}

std::uint64_t MaterialManager::ProgramStoragePost(const br::render::PublishedRendererState* state) const {
	const auto materialsModule = std::atomic_load(&m_materialsModule);
	const auto modules = state && materialsModule ? state->modules.payload.Get<br::render::PublishedModuleState>() : nullptr;
	const auto* family = modules ? modules->Find(materialsModule->ProgramFamily(org::materials::ProgramBuffer::Dynamic)) : nullptr;
	return family ? family->post : 0u;
}

void MaterialManager::SetDisplacementBoundsObserver(DisplacementBoundsObserver observer) {
	std::lock_guard lock(m_displacementBoundsObserverMutex);
	m_displacementBoundsObserver = std::move(observer);
}

void MaterialManager::PublishMaterialShapes(br::render::MaterialShapeChanges changes) {
	std::unordered_map<uint32_t, uint32_t> ids; // the material of each row named
	for (const uint32_t row : changes.timed) ids.try_emplace(row, UINT32_MAX);
	for (const uint32_t row : changes.changed) ids.try_emplace(row, UINT32_MAX);
	for (const auto& [row, bound] : changes.displacing) ids.try_emplace(row, UINT32_MAX);
	{
		RegistryLock registryLock(m_registryMutex);
		for (const auto& [id, slot] : m_materialIDSlotMapping) {
			if (const auto found = ids.find(slot); found != ids.end()) found->second = id;
		}
	}
	const auto translate = [&](std::vector<uint32_t>& rows) {
		for (uint32_t& row : rows) row = ids.at(row);
		std::erase(rows, UINT32_MAX);
	};
	translate(changes.timed);
	translate(changes.changed);
	for (auto& [row, bound] : changes.displacing) row = ids.at(row);
	std::erase_if(changes.displacing, [](const auto& entry) { return entry.first == UINT32_MAX; });
	m_materialShapes->Publish(changes);
}

void MaterialManager::ScheduleDirtyMaterialFlush() {
	bool expected = false;
	if (!m_dirtyMaterialFlushScheduled.compare_exchange_strong(
		expected, true, std::memory_order_acq_rel)) return;
	const bool submitted = m_snapshotCommitScope.Valid() &&
		TaskSchedulerManager::GetInstance().Submit(
			m_snapshotCommitScope, TaskLane::Streaming, TaskDomain::MaterialAcceptance,
			"MaterialManager::FlushDirtyMaterials",
			[this](const br::TaskContext& context) {
				MaterialAcceptanceScope acceptance;
				m_dirtyMaterialFlushScheduled.store(false, std::memory_order_release);
				if (context.StopRequested()) return;
				FlushDirtyMaterials();
				if (!m_dirtyMaterialIDs.empty() || !m_postedMaterialMutations.empty()) {
					ScheduleDirtyMaterialFlush();
				}
			});
	if (!submitted) m_dirtyMaterialFlushScheduled.store(false, std::memory_order_release);
}

void MaterialManager::FlushDirtyMaterials() {
	BT_ZONE_SCOPE("MaterialManager::FlushDirtyMaterials");
	// Authoring state, owned by this domain. The whole flush used to hold the
	// single mutation mutex, so every import worker asking for a material slot
	// queued behind it.
	AssertOnMaterialAcceptance("FlushDirtyMaterials");
	DrainPostedMaterialMutations();
	std::vector<uint32_t> dirtyMaterialIDs;
	dirtyMaterialIDs.swap(m_dirtyMaterialIDs);
	m_dirtyMaterialIDSet.clear();
	TracyPlot("MaterialManager.DirtyMaterialCount", static_cast<int64_t>(dirtyMaterialIDs.size()));
	const auto flushStart = std::chrono::steady_clock::now();
	std::size_t flushed = 0;
	for (const uint32_t materialID : dirtyMaterialIDs) {
		ZoneScopedN("MaterialManager::FlushDirtyMaterials::Material");
		ZoneValue(materialID);
		Material* material = nullptr;
		if (const auto materialIt = m_activeMaterialsByID.find(materialID);
			materialIt != m_activeMaterialsByID.end()) {
			material = materialIt->second;
		}
		std::shared_ptr<Material> ingestedOwner;
		if (!material) {
			if (const auto source = m_ingestedMaterialSourcesByID.find(materialID);
				source != m_ingestedMaterialSourcesByID.end()) {
				ingestedOwner = source->second.lock();
				material = ingestedOwner.get();
			}
		}
		if (!material) continue;
		FlushDirtyMaterial(*material, false);
		++flushed;
	}
	const auto now = std::chrono::steady_clock::now();
	if (!dirtyMaterialIDs.empty() && now - m_lastMaterialUpdateStatsLog >= std::chrono::seconds(1)) {
		m_lastMaterialUpdateStatsLog = now;
		spdlog::debug(
			"MaterialManager::FlushDirtyMaterials stats: elapsed_us={} dirtyMaterials visited={} flushed={} activeMaterials={}",
			std::chrono::duration_cast<std::chrono::microseconds>(now - flushStart).count(),
			dirtyMaterialIDs.size(), flushed, m_activeMaterialsByID.size());
	}
	LogContentProgramStats(false);
}

namespace {
	// clodMaterialSlot.hlsli's CLOD_RASTER_FLAG_*: the raster flags CLod decides by, carried in the coverage row.
	constexpr unsigned int kClodRasterFlagAlphaTest = 1u << 0u;
	constexpr unsigned int kClodRasterFlagDoubleSided = 1u << 1u;
	constexpr unsigned int kClodRasterFlagRayTranslucent = 1u << 2u;

	void AddCoverageRead(PerMaterialCoverageCB& row, DirectX::XMUINT4 read, unsigned int channel) {
		const unsigned int index = row.reads & kMaterialCoverageReadCountMask;
		(index == 0u ? row.read0 : row.read1) = read;
		row.reads = (row.reads & ~kMaterialCoverageReadCountMask) | (index + 1u);
		row.reads |= (channel & 3u) << (kMaterialCoverageChannelShift + 2u * index);
	}

	// The description's coverage, which the alpha tests read from MaterialInfo before stage 10: baseColorFactor.a x the base
	// colour texture's alpha x the opacity texture's channel, at the material's UV transform, against alphaCutoff.
	PerMaterialCoverageCB DescriptionCoverageRow(const MaterialData& base, unsigned int uvSet, unsigned int opacityChannel) {
		PerMaterialCoverageCB row;
		const unsigned int flags = base.materialFlags;
		if ((flags & MaterialFlags::MATERIAL_ALPHA_TEST) != 0u) row.rasterFlags |= kClodRasterFlagAlphaTest;
		if ((flags & MaterialFlags::MATERIAL_DOUBLE_SIDED) != 0u) row.rasterFlags |= kClodRasterFlagDoubleSided;
		row.factor = base.baseColorFactor.w;
		row.cutoff = base.alphaCutoff;
		row.uvTransformLinearDelta = base.uvTransformLinearDelta;
		row.uvTransformOffset = base.uvTransformOffset;
		row.ommIdentity = base.ommIdentity;
		row.source = kMaterialCoverageSourceDescription;
		if ((flags & MaterialFlags::MATERIAL_BASE_COLOR_TEXTURE) != 0u)
			AddCoverageRead(row, { base.baseColorTextureIndex, base.baseColorSamplerIndex, base.baseColorStreamingTextureID, 0u }, 3u);
		if ((flags & MaterialFlags::MATERIAL_OPACITY_TEXTURE) != 0u)
			AddCoverageRead(row, { base.opacityTextureIndex, base.opacitySamplerIndex, base.opacityStreamingTextureID, 0u }, opacityChannel);
		// The description's UV set (DescriptionCoverageUvSet).
		row.reads |= (std::min)(uvSet, kMaterialCoverageUvSetMask) << kMaterialCoverageUvSetShift;
		return row;
	}

	// Whether two rows compute the same coverage: the same factor, cutoff and transform (to float rounding) and the same reads in
	// either order. The raster flags are compared apart (ContentProgramStats' key counts).
	bool SameCoverage(const PerMaterialCoverageCB& a, const PerMaterialCoverageCB& b) {
		const auto nearlyEqual = [](float x, float y) { return std::abs(x - y) <= 1e-5f * (std::max)({ 1.0f, std::abs(x), std::abs(y) }); };
		if (!nearlyEqual(a.factor, b.factor) || !nearlyEqual(a.cutoff, b.cutoff) || !nearlyEqual(a.uvTransformLinearDelta.x, b.uvTransformLinearDelta.x) ||
			!nearlyEqual(a.uvTransformLinearDelta.y, b.uvTransformLinearDelta.y) || !nearlyEqual(a.uvTransformLinearDelta.z, b.uvTransformLinearDelta.z) ||
			!nearlyEqual(a.uvTransformLinearDelta.w, b.uvTransformLinearDelta.w) || !nearlyEqual(a.uvTransformOffset.x, b.uvTransformOffset.x) ||
			!nearlyEqual(a.uvTransformOffset.y, b.uvTransformOffset.y))
			return false;
		const unsigned int count = a.reads & kMaterialCoverageReadCountMask;
		if (count != (b.reads & kMaterialCoverageReadCountMask)) return false;
		if (((a.reads ^ b.reads) >> kMaterialCoverageUvSetShift & kMaterialCoverageUvSetMask) != 0u) return false;
		const auto read = [](const PerMaterialCoverageCB& row, unsigned int i) {
			const DirectX::XMUINT4& r = i == 0u ? row.read0 : row.read1;
			return std::array<unsigned int, 4>{ r.x, r.y, r.z, (row.reads >> (kMaterialCoverageChannelShift + 2u * i)) & 3u };
		};
		if (count == 0u) return true;
		if (count == 1u) return read(a, 0) == read(b, 0);
		return (read(a, 0) == read(b, 0) && read(a, 1) == read(b, 1)) || (read(a, 0) == read(b, 1) && read(a, 1) == read(b, 0));
	}
} // namespace

// The off-domain half of a content bind: converting the description and compiling it, which is most of a bind's cost (about
// 0.65 ms a row). Pure: it reads the job and the static providers only.
struct MaterialManager::ContentCompileResult {
	ContentCompileJob job;
	enum class Outcome { NoDescription, Gap, Failed, Compiled } outcome = Outcome::NoDescription;
	uint32_t gaps = 0;
	br::materials::MaterialDescriptionGraph converted;
	std::shared_ptr<const org::materials::graph::ProviderRegistry> providers; // the snapshot it compiled against (OP8.2)
	org::materials::graph::CompileResult compiled;
	std::string compileOptions = "content"; // the options' name for known usage (kContentMaximalOptionsName: on the family maximal)
	std::optional<org::materials::graph::Instance> proxy; // the proxy program's instance (stage 5c), until the program goes live
	org::materials::graph::CoverageRow coverage;          // the program's coverage row (stage 10)
	org::materials::graph::MaterialRayThrough rayThrough; // what rays let through it when it transmits (D168)
	uint64_t microseconds = 0;
};

void MaterialManager::OfferRowToContentPrograms(const br::render::MaterialRowArtifact& row) {
	// Every admission path lands its row here: the batched usage commit (static import, SARP) and a flushed material's row
	// reservation. The offer is posted, because this runs under the registry lock; the conversion and compile then run on
	// workers (EnqueueContentCompile) and the bind comes back as another posted mutation, so binding is not on the load's
	// critical path (Materials_Cutover.md stage 2d). Until then a row with no binding renders through the proxy with default
	// arguments (stage 14b), never the fixed path. Terrain rows too (OP7.2): their program is the terrain program, with the row's
	// terrain set and sample flags as its instance values.
	if (!m_programTable) return;
	ContentCompileJob offered{ row.materialID, row.materialSlot, row.sourceRevision, row.name, row.programSource };
	offered.graphSource = row.graphSource;
	offered.terrainSet = row.base.terrainSetIndex;
	offered.terrainSampleFlags = (row.base.materialFlags & MaterialFlags::MATERIAL_GEOMETRIC_DISPLACEMENT) != 0u
		? br::materials::kTerrainSampleGeometricDisplacement : 0u;
	// A terrain row's geometric displacement range, when it displaces by enough to matter (as the fixed path decided it).
	if (row.base.geometricDisplacementEnabled != 0u && row.base.geometricDisplacementMax - row.base.geometricDisplacementMin > 1e-5f) {
		offered.terrainDisplacementMin = row.base.geometricDisplacementMin;
		offered.terrainDisplacementMax = row.base.geometricDisplacementMax;
	}
	// D38: the program a row converts to must be a function of its description and its textures' real formats. A streamed
	// texture carries a stand-in format until its header is read (TextureAsset::ApplyPipelineSourceShape), and the material
	// flushes whenever it flushes, so a material whose description took its normal decode from a predicted format converted
	// to the reconstructed-Z decode on one launch and to the RGB decode on the next. Offer once the normal texture's shape is
	// known, with the description's normal channels taken from that format (NormalizeContentNormalChannels).
	const std::shared_ptr<TextureAsset> normalTexture = offered.source ? offered.source->normal.texture : SourceNormalTexture(offered.graphSource.get());
	auto post = [this](ContentCompileJob job) {
		NormalizeContentNormalChannels(job);
		PostMaterialMutation([this, job = std::move(job)]() mutable {
			if (!ContentRowCurrent(job)) return;
			// A row a scripted binding holds keeps it: no proxy bind, which would drop the scripted binding still pending.
			if (m_programTable->IsScriptedRow(job.slot)) return;
			if (!m_programTable->RowHasBinding(job.slot)) {
				if (const auto proxy = br::render::MakeBrMaterialProxyInstance({}))
					m_programTable->BindRowToProxy(job.slot, *proxy, [](uint32_t, const org::materials::graph::RoleBinding&) { return ::org::materials::ProgramTextureBinding{}; });
			}
			EnqueueContentCompile(std::move(job));
		});
	};
	if (normalTexture && !normalTexture->SourceShapeKnown()) {
		basic_telemetry::AddCounter("SARP.Material.ContentOfferAwaitingTextureShape");
		normalTexture->WhenSourceShapeKnown([weakLifetime = std::weak_ptr<void>(m_reservationLifetime), post, job = std::move(offered)]() mutable {
			if (const auto lifetime = weakLifetime.lock()) post(std::move(job));
		});
		return;
	}
	post(std::move(offered));
}

void MaterialManager::NormalizeContentNormalChannels(ContentCompileJob& job) {
	// The normal decode from the texture's real format, both ways: a two-channel map (BC5, RG) decodes with reconstructed Z
	// (channels 0,1,4) and a glTF graph source reconstructs Z too (Material::RefreshTextureBindings' rule); any other format
	// decodes the RGB it stores. Every producer derives 0,1,4 from the format alone (SARP's AssetBridge and MaterialBridge, the
	// NIF and USD importers, terrain), but may have read a stand-in or predicted format: SaveLab's BC3 normal maps were
	// described with 0,1,4 when processing predicted BC5 and with 0,1,2 when the header had been read (D38).
	const std::shared_ptr<TextureAsset> normalTexture = job.source ? job.source->normal.texture : SourceNormalTexture(job.graphSource.get());
	if (!normalTexture) return;
	bool twoChannel = false;
	switch (normalTexture->Format()) {
	case rhi::Format::BC5_UNorm:
	case rhi::Format::BC5_SNorm:
	case rhi::Format::R8G8_UNorm:
	case rhi::Format::R8G8_SNorm:
		twoChannel = true;
		break;
	default:
		break;
	}
	if (!job.source && job.graphSource->kind == MaterialGraphSourceKind::Skyrim) {
		// A Skyrim source (OP11.2b) states the decode as its block's normal read does (SkyrimArgumentsFromDescription): 0,1,4
		// is reconstructZ with channels 0,1,2. The same rule as the description's below, on the block.
		const org::materials::graph::library::NormalSlot& normal = job.graphSource->skyrim.surface.normal;
		const bool described = normal.reconstructZ && normal.texture.channels[0] == 0u && normal.texture.channels[1] == 1u;
		if (twoChannel != described) {
			auto edited = std::make_shared<MaterialGraphSource>(*job.graphSource);
			org::materials::graph::library::NormalSlot& n = edited->skyrim.surface.normal;
			n.reconstructZ = twoChannel;
			for (uint8_t i = 0; i < 3u; ++i) n.texture.channels[i] = i;
			job.graphSource = std::move(edited);
		}
		return;
	}
	if (job.source) {
		const std::vector<uint32_t> reconstructedZ{ 0u, 1u, 4u };
		const std::vector<uint32_t>& channels = job.source->normal.channels;
		const bool describedReconstructedZ = channels.size() >= 3u && channels[0] == 0u && channels[1] == 1u && channels[2] == 4u;
		if (twoChannel != describedReconstructedZ) {
			auto edited = std::make_shared<MaterialDescription>(*job.source);
			edited->normal.channels = twoChannel ? reconstructedZ : std::vector<uint32_t>{ 0u, 1u, 2u };
			job.source = std::move(edited);
		}
	}
	if (twoChannel && job.graphSource && job.graphSource->kind == MaterialGraphSourceKind::Gltf && !job.graphSource->gltf.normal.reconstructZ) {
		auto edited = std::make_shared<MaterialGraphSource>(*job.graphSource);
		edited->gltf.normal.reconstructZ = true;
		edited->gltf.normal.texture.channels = { 0, 1, 2, 3 };
		job.graphSource = std::move(edited);
	}
}

bool MaterialManager::ContentRowCurrent(const ContentCompileJob& job) {
	// The row is still this material's, at this revision, and live. A row a newer row has replaced is skipped: the newer
	// row makes its own offer. A retired slot cannot have a new owner yet (ReleaseRetiredMaterialSlot runs after the
	// retirement), so a slot that passes here is the job's until this acceptance task ends.
	RegistryLock registryLock(m_registryMutex);
	const auto current = m_materialRowSourceRevisions.find(job.materialID);
	const auto mapping = m_materialIDSlotMapping.find(job.materialID);
	return current != m_materialRowSourceRevisions.end() && current->second == job.revision &&
		mapping != m_materialIDSlotMapping.end() && mapping->second == job.slot &&
		job.slot < m_materialUsageCounts.size() && m_materialUsageCounts[job.slot] != 0u;
}

void MaterialManager::EnqueueContentCompile(ContentCompileJob job) {
	br::render::AddBrMaterialContentCompiles(1);
	m_contentCompileJobs.push(std::move(job));
	// At most a few workers; each drains the queue.
	constexpr uint32_t kMaxWorkers = 4u;
	uint32_t workers = m_contentCompileWorkers.load(std::memory_order_acquire);
	while (workers < kMaxWorkers) {
		if (!m_contentCompileWorkers.compare_exchange_weak(workers, workers + 1u, std::memory_order_acq_rel)) continue;
		const bool submitted = m_snapshotCommitScope.Valid() && TaskSchedulerManager::GetInstance().SubmitCpu(
			m_snapshotCommitScope, TaskLane::Background, TaskDomain::General, "MaterialManager::CompileContentPrograms",
			[this](const br::TaskContext& context) { RunContentCompileWorker(context); });
		if (!submitted) m_contentCompileWorkers.fetch_sub(1u, std::memory_order_acq_rel);
		break;
	}
}

void MaterialManager::RunContentCompileWorker(const br::TaskContext& context) {
	for (;;) {
		ContentCompileJob job;
		while (!context.StopRequested() && m_contentCompileJobs.try_pop(job)) {
			auto result = std::make_shared<ContentCompileResult>(CompileContentProgram(std::move(job)));
			PostMaterialMutation([this, result] {
				ApplyContentCompileResult(*result);
				br::render::AddBrMaterialContentCompiles(-1);
			});
		}
		m_contentCompileWorkers.fetch_sub(1u, std::memory_order_acq_rel);
		// A job pushed after the queue looked empty, while every worker was still counted, has no worker: take it.
		if (context.StopRequested() || m_contentCompileJobs.empty()) return;
		if (m_contentCompileWorkers.fetch_add(1u, std::memory_order_acq_rel) >= 4u) {
			m_contentCompileWorkers.fetch_sub(1u, std::memory_order_acq_rel);
			return;
		}
	}
}

MaterialManager::ContentCompileResult MaterialManager::CompileContentProgram(ContentCompileJob job) {
	ZoneScopedN("MaterialManager::CompileContentProgram");
	ContentCompileResult result;
	result.job = std::move(job);
	const auto start = std::chrono::steady_clock::now();
	const auto finish = [&] {
		result.microseconds = static_cast<uint64_t>(
			std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count());
	};
	const std::shared_ptr<const MaterialDescription>& source = result.job.source;
	if (!source && !result.job.graphSource) {
		// The proxy with default arguments (stage 14b): the row still renders through a program.
		result.proxy = br::render::MakeBrMaterialProxyInstance({});
		finish();
		return result;
	}
	result.converted = !source ? br::materials::BuildMaterialGraphSourceGraph(*result.job.graphSource)
		: br::materials::BuildMaterialDescriptionGraph(*source,
			br::materials::TerrainGraphArguments{ result.job.terrainSet, result.job.terrainSampleFlags, result.job.terrainDisplacementMin,
				result.job.terrainDisplacementMax });
	// A network that does not build or a document that does not load (OP9.6): an empty graph, which binds the row's proxy.
	if (!result.converted.error.empty() && !result.converted.terrain)
		spdlog::warn("Material programs: '{}' renders as its proxy: {}", result.job.name, result.converted.error);
	if (result.converted.gaps != 0u) {
		result.outcome = ContentCompileResult::Outcome::Gap;
		result.gaps = result.converted.gaps;
		finish();
		return result;
	}
	result.providers = br::render::ContentProgramProviders();
	result.compiled = org::materials::graph::CompileMaterial(result.converted.graph, *result.providers, br::render::ContentProgramOptions());
	result.proxy = br::render::MakeBrMaterialProxyInstance(result.converted.arguments);
	result.outcome = result.compiled.Ok() && !org::materials::graph::HasErrors(result.compiled.diagnostics)
		? ContentCompileResult::Outcome::Compiled : ContentCompileResult::Outcome::Failed;
	// D182 (MaterialGraphSource::bindFamilyMaximal): a material of a host's closed set binds its family's maximal program (its
	// absent optional textures neutral; a masked or blended one keeps its coverage reads, CompileOptions::familyMaximal) unless the
	// program-set archive holds its own program. A preprocess compiles the set's maximal programs, so this bind compiles nothing;
	// content whose own program the preprocess built keeps it.
	// Test switch: BR_MATERIAL_BIND_FAMILY_MAXIMAL=0 turns the policy off (every material binds its own program; the A/B of
	// the maximal programs' cost and images).
	static const bool bindFamilyMaximal = !br::runtime::renderer_settings::ReadFalsyEnvironmentFlag("BR_MATERIAL_BIND_FAMILY_MAXIMAL");
	if (bindFamilyMaximal && result.outcome == ContentCompileResult::Outcome::Compiled && result.job.graphSource &&
		result.job.graphSource->bindFamilyMaximal) {
		const org::materials::graph::Program& member = *result.compiled.program;
		if (member.family.valid && !(member.hash == member.family.maximal) && !br::render::BrMaterialProgramSources().Archived(member.hash.value)) {
			org::materials::graph::CompileResult maximal = org::materials::graph::CompileMaterial(result.converted.graph, *result.providers, br::render::ContentMaximalProgramOptions());
			if (maximal.Ok() && !org::materials::graph::HasErrors(maximal.diagnostics) && maximal.program->family.valid && maximal.program->family.id == member.family.id &&
				maximal.program->coverage.cls == member.coverage.cls) {
				if (!(maximal.program->hash == member.hash)) {
					result.compiled = std::move(maximal);
					result.compileOptions = br::render::kContentMaximalOptionsName;
				}
			} else {
				spdlog::warn("Material programs: '{}' cannot bind its family's maximal program; it binds its own", result.job.name);
			}
		}
	}
	if (result.outcome == ContentCompileResult::Outcome::Compiled) {
		result.coverage = org::materials::graph::DeriveCoverageRow(*result.compiled.program, result.compiled.instance, *result.providers);
		// What ray tests let through a transmitting material (D168); nothing is evaluated for one that does not transmit.
		result.rayThrough = org::materials::graph::DeriveRayThrough(result.converted.graph, *result.providers);
	}
	finish();
	return result;
}

void MaterialManager::RecompileForProviders(const std::vector<std::string>& registered) {
	// Exactly the rows whose program left one of the registered names unbound (ProviderDependents), still current.
	for (const uint64_t key : m_providerDependents.TakeInvalidated(registered)) {
		const auto waiting = m_providerWaitingJobs.find(static_cast<uint32_t>(key));
		if (waiting == m_providerWaitingJobs.end()) continue;
		ContentCompileJob job = std::move(waiting->second);
		m_providerWaitingJobs.erase(waiting);
		if (!ContentRowCurrent(job)) continue;
		++m_contentProgramStats.providerRecompiles;
		spdlog::info("Material programs: '{}' recompiles: a provider it left unbound registered", job.name);
		EnqueueContentCompile(std::move(job));
	}
}

void MaterialManager::ApplyContentCompileResult(const ContentCompileResult& result) {
	if (!m_programTable) return;
	if (!ContentRowCurrent(result.job)) return;
	ZoneScopedN("MaterialManager::ApplyContentCompileResult");
	ContentProgramStats& stats = m_contentProgramStats;
	const unsigned int materialSlot = result.job.slot;
	// Scripted binds outrank content offers: a content result that lands after a scripted `material.program` bind of the
	// row, in whatever order the two arrived, neither binds, proxies nor unbinds the row, and leaves its coverage alone.
	if (m_programTable->IsScriptedRow(materialSlot)) {
		spdlog::info("Material programs: '{}' has a scripted binding; its content program result is not applied", result.job.name);
		return;
	}
	// Names its link left unbound (OP8.2): a registration of one of them recompiles the row. One registered since this compile's
	// snapshot was taken (the registration's recompile may have run before this result landed) recompiles it now.
	{
		const std::vector<std::string>& unbound = result.compiled.unboundNames;
		const bool compiled = result.outcome == ContentCompileResult::Outcome::Compiled || result.outcome == ContentCompileResult::Outcome::Failed;
		if (compiled && !unbound.empty()) {
			const auto current = br::render::ContentProgramProviders();
			const bool boundSince = current != result.providers
				&& std::ranges::any_of(unbound, [&](const std::string& name) { return current->Find(name) != nullptr; });
			if (boundSince) {
				m_providerDependents.Forget(materialSlot);
				m_providerWaitingJobs.erase(materialSlot);
				++stats.providerRecompiles;
				spdlog::info("Material programs: '{}' compiled before a provider it reads registered; compiling it again", result.job.name);
				EnqueueContentCompile(result.job);
			} else {
				m_providerDependents.Note(materialSlot, unbound);
				m_providerWaitingJobs.insert_or_assign(materialSlot, result.job);
			}
		} else {
			m_providerDependents.Forget(materialSlot);
			m_providerWaitingJobs.erase(materialSlot);
		}
	}
	const std::string& name = result.job.name;
	// A role's texture: the asset's SRV (the white fallback until it has an image; streamed images resolve on the GPU by the
	// streaming id), its sampler, and whether its view decodes sRGB (the asset was loaded as sRGB).
	const MaterialTextureFallbacks fallbacks = TextureFallbacks();
	const auto resolve = [&](uint32_t, const org::materials::graph::RoleBinding& role) {
		::org::materials::ProgramTextureBinding t;
		const auto found = result.converted.textures.find(role.file);
		if (found == result.converted.textures.end() || !found->second || !m_descriptorService) return t;
		const std::shared_ptr<TextureAsset>& texture = found->second;
		const auto image = texture->ImagePtr();
		if (!image && fallbacks.white == MaterialTextureFallbacks::kUnset) return t;
		t.descriptorIndex = image ? image->GetSRVInfo(0).slot.index : fallbacks.white;
		t.samplerIndex = texture->SamplerDescriptorIndex(*m_descriptorService);
		t.streamingTextureID = IsMaterialTextureStreamingEnabledSetting() ? texture->GetStreamingTextureID() : 0u;
		t.srgbView = texture->Meta().preferSRGB;
		return t;
	};
	// A row with no program of its own renders through the proxy (stage 14b); without a proxy instance it keeps its variant.
	const auto toProxy = [&] {
		if (result.proxy) m_programTable->BindRowToProxy(materialSlot, *result.proxy, resolve);
		else m_programTable->UnbindRow(materialSlot);
		SetSlotCoverage(materialSlot, {});
	};
	switch (result.outcome) {
	case ContentCompileResult::Outcome::NoDescription:
		++stats.noDescription;
		spdlog::info("Material programs: '{}' has no description; it renders through the proxy", name);
		toProxy();
		return;
	case ContentCompileResult::Outcome::Gap:
		++stats.gapRows;
		for (uint32_t bit = 0; bit < 32u; ++bit) {
			if ((result.gaps & (1u << bit)) != 0u) ++stats.gaps[1u << bit];
		}
		// The census line (Materials_Cutover.md stage 4f): each row left on the old path, by name and gap reason. Gap rows are few.
		spdlog::info("Material programs: '{}' keeps the old path (gaps: {})", name, br::materials::DescribeDescriptionGraphGaps(result.gaps));
		m_programTable->UnbindRow(materialSlot);
		SetSlotCoverage(materialSlot, {});
		return;
	case ContentCompileResult::Outcome::Failed:
		++stats.failedRows;
		spdlog::warn("Material programs: '{}' does not compile; it renders through the proxy:\n{}", name,
			org::materials::graph::FormatDiagnostics(result.compiled.diagnostics));
		toProxy();
		return;
	case ContentCompileResult::Outcome::Compiled:
		break;
	}
	const org::materials::graph::CompileResult& compiled = result.compiled;
	// Bound without a feature the library has no form for (stage 14a): counted, and logged per row. Such rows are few.
	if (result.converted.approximations != 0u) {
		for (uint32_t bit = 0; bit < 32u; ++bit) {
			if ((result.converted.approximations & (1u << bit)) != 0u) ++stats.approximations[1u << bit];
		}
		spdlog::warn("Material programs: '{}' binds without: {}", name,
			br::materials::DescribeDescriptionGraphApproximations(result.converted.approximations));
	}
	auto sourceIt = m_contentSources.find(compiled.program->hash.value);
	if (sourceIt == m_contentSources.end()) {
		sourceIt = m_contentSources.emplace(compiled.program->hash.value, org::materials::graph::GenerateProgramHlsl(*compiled.program, *result.providers, br::render::BrMaterialProgramSources().Hlsl())).first;
	}
	br::render::MaterialProgramBinding binding;
	binding.material = name;
	binding.program = compiled.program;
	binding.instance = compiled.instance;
	binding.source = sourceIt->second;
	// The displacement's bound is the program's, over the instance's values and the renderer's scales (ProgramRuntime::
	// DisplacementBound).
	binding.hostEvaluationDebug = result.converted.terrain;
	// Known usage (OP9.7): read while the bind registers a new program, within this call, so not owned.
	binding.sourceGraph = std::shared_ptr<const org::materials::graph::MaterialGraph>(std::shared_ptr<const void>(), &result.converted.graph);
	binding.compileOptions = result.compileOptions;
	const std::string error = m_programTable->BindRow(binding, materialSlot, resolve, result.proxy ? &*result.proxy : nullptr);
	stats.compileMicroseconds += result.microseconds;
	if (!error.empty()) {
		++stats.failedRows;
		spdlog::warn("Material programs: '{}' does not bind ({}); it renders through the proxy", name, error);
		toProxy();
		return;
	}
	++stats.bound;
	// BR_MATERIAL_PROGRAM_BIND_LOG=1: one line per content bind, with what of the description picks the program's structure, so two
	// launches' conversions can be compared material by material (Materials_Cutover.md D38).
	static const bool bindLog = br::runtime::renderer_settings::ReadTruthyEnvironmentFlag("BR_MATERIAL_PROGRAM_BIND_LOG");
	if (bindLog) {
		const MaterialDescription* d = result.job.source.get();
		spdlog::info("Material programs: bind '{}' id {} slot {} rev {} -> {}{} blend {} cutoff {} opacity {}{} base '{}' normal '{}' height '{}' override '{}' normalfmt {} known {} channels {}",
			name, result.job.materialID, materialSlot, result.job.revision, binding.source.fileName,
			result.compileOptions == br::render::kContentMaximalOptionsName ? " (family maximal)" : "",
			d ? static_cast<int>(d->blendState) : -1, d ? d->alphaCutoff : 0.0f, d ? d->opacity.factor.Get() : 0.0f,
			d && HasMaterialTextureBinding(d->opacity) ? " tex" : "", d ? d->baseColor.sourcePath : std::string{},
			d ? d->normal.sourcePath : std::string{}, d ? d->heightMap.sourcePath : std::string{},
			d ? d->staticTextureOverrideSourceName : std::string{},
			d && d->normal.texture ? static_cast<int>(d->normal.texture->Format()) : -1,
			d && d->normal.texture ? (d->normal.texture->SourceShapeKnown() ? 1 : 0) : -1,
			d ? std::format("{}", d->normal.channels) : std::string{});
	}
	ApplyContentCoverage(result);
}

// The bound program's coverage row and raster flags (Materials_Cutover.md stage 10), counted against the description's.
void MaterialManager::ApplyContentCoverage(const ContentCompileResult& result) {
	ContentProgramStats& stats = m_contentProgramStats;
	const unsigned int materialSlot = result.job.slot;
	const org::materials::graph::Program& program = *result.compiled.program;
	SlotCoverage coverage;
	coverage.bound = true;
	coverage.row = result.coverage;
	coverage.alphaTest = program.alphaMode == org::materials::graph::AlphaMode::Mask;
	coverage.twoSided = program.twoSided;
	coverage.textures = br::render::CoverageRowTextures(coverage.row, result.compiled.instance, result.converted.textures);
	coverage.programmable = coverage.alphaTest && program.coverage.cls == org::materials::graph::CoverageClass::Programmable;
	coverage.keyEligible = BrProgramKeyEligible(program);
	coverage.rayThrough = result.rayThrough;
	if (coverage.rayThrough.transmits) {
		const org::materials::graph::MaterialRayThrough& t = coverage.rayThrough;
		spdlog::info("Material programs: '{}' transmits for rays: {:.3f}/{:.3f}/{:.3f} per face, {}{}", result.job.name, t.transmission.x,
			t.transmission.y, t.transmission.z, t.straight ? std::format("a thin sheet of optical thickness {:.3f}/{:.3f}/{:.3f}", t.sigmaA.x, t.sigmaA.y, t.sigmaA.z)
				: t.thick ? std::format("thick, sigma_a {:.3f}/{:.3f}/{:.3f}", t.sigmaA.x, t.sigmaA.y, t.sigmaA.z) : std::string("thin"),
			t.evaluated ? "" : " (not evaluated: clear thin defaults)");
	}
	// The row's own micromaps (OP6.2): the preprocessor bakes them from this coverage (ContentMaterialCoverage); none for class 3
	// (org::materials::graph::CoverageRowMicromapEligible, then the host's own condition: processed textures).
	if (org::materials::graph::CoverageRowMicromapEligible(program, coverage.row)) {
		if (const auto row = br::render::ProgramMaterialCoverage(program, coverage.row, coverage.textures))
			coverage.ommIdentity = br::render::MaterialCoverageOmmIdentity(*row);
	}
	++stats.coverageClasses[(std::min)(static_cast<size_t>(program.coverage.cls), stats.coverageClasses.size() - 1u)];
	if (coverage.row.test) ++(coverage.row.exact ? stats.coverageExact : stats.coverageProjected);
	if (coverage.row.test && coverage.row.uvSet != 0u) ++stats.coverageUvSet;
	if (coverage.row.test && !coverage.row.exact)
		spdlog::debug("Material programs: '{}' coverage is the class 1 projection ({})", result.job.name, coverage.row.reason);
	// Class 2 content: no importer emits it and no content path bakes its mask (Materials_Cutover.md W14). Loud, and the gate fails.
	if (coverage.row.test && program.coverage.cls == org::materials::graph::CoverageClass::Bakeable) {
		++stats.coverageMasksMissing;
		spdlog::error("Material programs: '{}' has class 2 coverage and no baked mask (no content path bakes one, W14); it runs as the "
			"class 1 projection", result.job.name);
	}

	// The raster key from the program's metadata against the material's technique (OP6.5: applied, UpdateRowRasterKeys).
	const bool signatureValid = materialSlot < m_materialUploadSignatures.size() && m_materialUploadSignatures[materialSlot].valid;
	if (signatureValid) {
		const uint32_t material = m_materialUploadSignatures[materialSlot].techniqueRasterFlags;
		const uint32_t keyFlags = br::render::BrMaterialProgramKeyFlags(coverage.alphaTest, coverage.twoSided);
		std::vector<std::string> keys;
		if ((keyFlags & MaterialRasterFlagsAlphaTest) != (material & MaterialRasterFlagsAlphaTest)) {
			++stats.keyAlphaTest;
			keys.emplace_back("alpha test");
		}
		if ((keyFlags & MaterialRasterFlagsDoubleSided) != (material & MaterialRasterFlagsDoubleSided)) {
			++stats.keyTwoSided;
			keys.emplace_back("two-sided");
		}
		if (!keys.empty()) {
			std::string list;
			for (const std::string& key : keys) list += (list.empty() ? "" : ", ") + key;
			spdlog::info("Material programs: '{}' raster keys differ from the material's (drawn with the program's): {}", result.job.name, list);
		}
	}
	SetSlotCoverage(materialSlot, std::move(coverage));
	if (signatureValid) {
		bool differs = false;
		const PerMaterialCoverageCB row = BuildCoverageRow(materialSlot, m_materialUploadSignatures[materialSlot].materialData, &differs);
		if (row.source == kMaterialCoverageSourceDescription && result.coverage.test && !result.coverage.reads.empty()) ++stats.coverageUnresolved;
		// A graph-sourced row has no description coverage to differ from (CS1b): its row tests nothing until the program binds. A
		// Skyrim source's row is its description's (OP11.2b), so it is compared as a description's.
		if (differs && MaterialDescriptionRow(result.job.source, result.job.graphSource)) {
			++stats.coverageDiffers;
			spdlog::info("Material programs: '{}' coverage differs from the description's (factor {} cutoff {} reads {}; description factor {} cutoff {} reads {})",
				result.job.name, row.factor, row.cutoff, row.reads & kMaterialCoverageReadCountMask,
				m_materialUploadSignatures[materialSlot].materialData.baseColorFactor.w, m_materialUploadSignatures[materialSlot].materialData.alphaCutoff,
				DescriptionCoverageRow(m_materialUploadSignatures[materialSlot].materialData, m_materialUploadSignatures[materialSlot].descriptionCoverageUvSet,
					m_materialUploadSignatures[materialSlot].descriptionCoverageOpacityChannel).reads &
					kMaterialCoverageReadCountMask);
		}
	}
}

void MaterialManager::LogContentProgramStats(bool force) {
	if (!m_programTable) return;
	const ContentProgramStats& stats = m_contentProgramStats;
	if (stats.bound + stats.gapRows + stats.failedRows + stats.noDescription == 0u) return;
	const br::render::BrMaterialProgramTable::Stats table = m_programTable->GetStats();
	// Logged on change: at most every 2 s while bindings are pending, always when the last one goes live.
	const std::array<uint32_t, 23> key{ table.programs, table.liveRows, table.pendingRows, stats.bound, stats.gapRows, stats.failedRows,
		stats.noDescription, table.retiredPrograms, table.freeInstanceRows, table.proxyRows, stats.coverageExact, stats.coverageProjected,
		stats.coverageDiffers, stats.coverageUnresolved, stats.coverageUvSet, stats.keyAlphaTest, stats.keyTwoSided, stats.coverageClasses[0],
		stats.coverageClasses[1], stats.coverageClasses[2], stats.coverageClasses[3], stats.coverageMasks, stats.coverageMasksMissing };
	if (!force && key == m_lastContentProgramKey) return;
	const auto now = std::chrono::steady_clock::now();
	if (!force && table.pendingRows != 0u && now - m_lastContentProgramLog < std::chrono::seconds(2)) return;
	m_lastContentProgramLog = now;
	m_lastContentProgramKey = key;
	std::string gaps;
	for (const auto& [bit, rows] : stats.gaps) {
		gaps += std::format(" {}={}", br::materials::DescribeDescriptionGraphGaps(bit), rows);
	}
	for (const auto& [bit, rows] : stats.approximations) {
		gaps += std::format(" (bound without {}: {})", br::materials::DescribeDescriptionGraphApproximations(bit), rows);
	}
	spdlog::info("Material programs (content): {} programs ({} retired), {} rows live ({} on the proxy), {} pending, {} instance rows "
		"free; binds {} ({:.1f} ms converting and compiling), old path: gaps {}{}, failed {}, no description {}",
		table.programs, table.retiredPrograms, table.liveRows, table.proxyRows, table.pendingRows, table.freeInstanceRows, stats.bound,
		stats.compileMicroseconds / 1000.0, stats.gapRows, gaps, stats.failedRows, stats.noDescription);
	// Stage 10: alpha tests read the programs' coverage rows; the CLod raster flags come from the programs' metadata.
	spdlog::info("Material programs (coverage): tested rows exact {}, class 1 projection {}; differ from the description {}, unresolved {}, "
		"on a UV set other than 0 (applied) {}; raster keys differing from the material's (applied): alpha test {}, two-sided {}; bound programs by "
		"coverage class: 0 opaque {}, 1 canonical {}, 2 bakeable {}, 3 programmable {}; rows on a baked coverage mask {}, class 2 rows "
		"with no mask {}",
		stats.coverageExact, stats.coverageProjected, stats.coverageDiffers, stats.coverageUnresolved, stats.coverageUvSet, stats.keyAlphaTest,
		stats.keyTwoSided, stats.coverageClasses[0], stats.coverageClasses[1], stats.coverageClasses[2], stats.coverageClasses[3],
		stats.coverageMasks, stats.coverageMasksMissing);
}

void MaterialManager::ProcessPendingMaterialUpdates(uint64_t frameIndex) {
	ZoneScopedN("MaterialManager::ProcessPendingMaterialUpdates");
	// The frame tick is a queue notification; it must not wait behind the
	// acceptance-domain flush that holds the mutation mutex.
	if (m_textureStreamingManager) {
		BT_ZONE_SCOPE("MaterialManager::ProcessPendingMaterialUpdates::TextureStreaming::EnqueueFrameTick");
		m_textureStreamingManager->EnqueueFrameTick(frameIndex);
	}
	// Scripted bindings waiting for their coverage mask's upload (OP6.2b) bind once it is shader-ready (or failed: then without it).
	{
		std::lock_guard lock(m_maskedBindMutex);
		MaterialTextureTransferService* transfer = m_textureFactory ? m_textureFactory->GetMaterialTextureTransferService() : nullptr;
		for (auto it = m_maskedBindsWaiting.begin(); transfer && it != m_maskedBindsWaiting.end();) {
			const auto image = it->mask->ImagePtr();
			const bool failed = !image || transfer->HasFailed(image);
			if (!failed && !transfer->IsShaderReady(image)) {
				++it;
				continue;
			}
			if (failed) spdlog::error("Material programs: the coverage mask of '{}' did not upload", it->binding.material);
			PostMaterialMutation([this, bind = std::move(*it), failed] { ApplyMaterialProgramBind(bind.binding, failed ? nullptr : bind.mask, bind.done); });
			it = m_maskedBindsWaiting.erase(it);
		}
	}
	const auto& lateReadbackPath = MaterialTextureLateReadbackPath();
	if (!m_traceLateReadbackRequested && frameIndex >= 600u && !lateReadbackPath.empty()) {
		if (const auto texture = m_traceBaseColorTexture.lock()) {
			const auto published = texture->GetPublishedBindingSnapshot().image;
			if (published && published->HasValidBackingResource() && m_requestTextureReadback) {
				m_traceLateReadbackRequested = true;
				const uint64_t resourceID = published->GetGlobalResourceID();
				spdlog::info(
					"SARP material texture trace: requesting late base-color readback resource={} frame={}.",
					resourceID,
					frameIndex);
				m_requestTextureReadback(
					published,
					lateReadbackPath,
					[resourceID, lateReadbackPath]() {
						spdlog::info(
							"SARP material texture trace: completed late base-color readback resource={} output='{}'.",
							resourceID,
							org::PathText(lateReadbackPath));
					});
			}
		}
	}

	// Dirty material rows are flushed on the material acceptance domain
	// (ScheduleDirtyMaterialFlush); nothing else here touches the state graph.
}

unsigned int MaterialManager::IncrementMaterialUsageCount(
	Material& material, bool refreshTextureBindings, unsigned int count) {
	ZoneScopedN("MaterialManager::IncrementMaterialUsageCount");
	ZoneValue(material.GetMaterialID());
	const uint32_t materialID = material.GetMaterialID();
	if (count == 0u) {
		ZoneScopedN("MaterialManager::IncrementMaterialUsageCount::CountZeroSlotLookup");
		return GetMaterialSlot(materialID);
	}

	// Registry work only, in one short critical section: the slot and the usage
	// count. Building the row, tracking textures and journaling all belong to
	// the acceptance domain and are handed over below.
	unsigned int materialSlot = 0;
	bool firstUse = false;
	{
		RegistryLock registryLock(m_registryMutex);
		const auto existingSlotIt = m_materialIDSlotMapping.find(materialID);
		const bool alreadyResident =
			existingSlotIt != m_materialIDSlotMapping.end()
			&& existingSlotIt->second < m_materialUsageCounts.size()
			&& m_materialUsageCounts[existingSlotIt->second] > 0u;
		TracyPlot("MaterialManager.IncrementUsage.AlreadyResident", alreadyResident ? int64_t{ 1 } : int64_t{ 0 });
		materialSlot = alreadyResident
			? existingSlotIt->second
			: GetMaterialSlotLocked(materialID, refreshTextureBindings
				? std::optional<MaterialData>{ material.GetData() } : std::nullopt);
		m_materialUsageCounts[materialSlot] += count;
		firstUse = m_materialUsageCounts[materialSlot] == count;
	}

	const auto activate = [this, materialID, &material] {
		m_activeMaterialsByID[materialID] = &material;
	};
	if (!firstUse) {
		if (OnMaterialAcceptanceDomain()) activate();
		else PostMaterialMutation([this, materialID, target = &material] {
			m_activeMaterialsByID[materialID] = target;
		});
		return materialSlot;
	}

	const auto applyFirstUse = [this, materialID, refreshTextureBindings](Material& target) {
		m_activeMaterialsByID[materialID] = &target;
		if (refreshTextureBindings) {
			// The row is gated on its texture bindings by the graph, so it does
			// not matter that this now happens a slice later than the caller.
			FlushDirtyMaterial(target, true);
			return;
		}
		UpdateMaterialTextureUsage(target, 1);
		TrackMaterialTextureAssets(target, 1);
		MarkMaterialDirty(target);
	};
	if (OnMaterialAcceptanceDomain()) {
		applyFirstUse(material);
		return materialSlot;
	}
	PostMaterialMutation([this, applyFirstUse, target = &material] { applyFirstUse(*target); });
	return materialSlot;
}

void MaterialManager::RegisterMaterialSource(const std::shared_ptr<Material>& material) {
	if (!material) return;
	const auto materialID = material->GetMaterialID();
	if (OnMaterialAcceptanceDomain()) {
		m_ingestedMaterialSourcesByID[materialID] = material;
		return;
	}
	// Weak, as the map stores it: posting must not extend the material's life.
	PostMaterialMutation([this, materialID, weak = std::weak_ptr<Material>(material)] {
		m_ingestedMaterialSourcesByID[materialID] = weak;
	});
}

void MaterialManager::SetRendererStateServices(br::render::RendererStateRequestService* requests,
	std::shared_ptr<org::runtime::IUploadService> uploads) {
	m_rendererStateRequests = requests;
	m_uploadService = uploads;
	if (requests && !m_materialBufferFamilies[0]) {
		m_materialBufferFamilies[0] = std::make_unique<br::render::VersionedBufferFamily>(requests->VersionedBuffers(),
			br::render::VersionedBufferFamily::Config{
				{ br::render::ArtifactKind::BufferVersion, 0, br::render::kMaterialBaseTableVariant },
				"Published::PerMaterialDataBuffer", sizeof(PerMaterialCB), false, false,
				br::render::PublishedFragmentKind::Materials,
				br::render::PublishedResourceUsage::ShaderResource, br::render::kMaterialBaseTableVariant });
		m_materialBufferFamilies[1] = std::make_unique<br::render::VersionedBufferFamily>(requests->VersionedBuffers(),
			br::render::VersionedBufferFamily::Config{
				{ br::render::ArtifactKind::BufferVersion, 0, br::render::kMaterialCoverageTableVariant },
				"Published::PerMaterialCoverageBuffer", sizeof(PerMaterialCoverageCB), false, false,
				br::render::PublishedFragmentKind::Materials,
				br::render::PublishedResourceUsage::ShaderResource, br::render::kMaterialCoverageTableVariant });
		m_materialBaseJournal.SetBackingPool(m_materialBufferFamilies[0]->Configuration().pool);
		m_materialCoverageJournal.SetBackingPool(m_materialBufferFamilies[1]->Configuration().pool);
	}
	if (m_textureStreamingManager) m_textureStreamingManager->SetRendererStateRequestService(requests, uploads);
}

void MaterialManager::SetDescriptorService(std::shared_ptr<org::runtime::IDescriptorService> descriptors) {
	if (m_descriptorService == descriptors) return;
	m_descriptorService = std::move(descriptors);
	if (m_textureStreamingManager) m_textureStreamingManager->SetDescriptorService(m_descriptorService);
	// Every existing material's descriptor indices are now stale.
	RedirtyAllMaterials();
}

void MaterialManager::RedirtyAllMaterials() {
	// Re-dirtying walks the acceptance domain's own maps, so it runs there.
	const auto redirtyAll = [this] {
		for (const auto& [materialID, material] : m_activeMaterialsByID) {
			if (material && m_dirtyMaterialIDSet.insert(materialID).second)
				m_dirtyMaterialIDs.push_back(materialID);
		}
		for (const auto& [materialID, weakMaterial] : m_ingestedMaterialSourcesByID) {
			if (!weakMaterial.expired() && m_dirtyMaterialIDSet.insert(materialID).second)
				m_dirtyMaterialIDs.push_back(materialID);
		}
	};
	if (OnMaterialAcceptanceDomain()) {
		redirtyAll();
		ScheduleDirtyMaterialFlush();
		return;
	}
	PostMaterialMutation(redirtyAll);
}

MaterialTextureFallbacks MaterialManager::TextureFallbacks() const {
	const auto packed = m_textureFallbackIndices.load(std::memory_order_acquire);
	if (packed == kNoTextureFallbacks) return {};
	return { static_cast<uint32_t>(packed & 0xffffffffull), static_cast<uint32_t>(packed >> 32u) };
}

void MaterialManager::CreateTextureFallbacks(TextureFactory& textureFactory) {
	if (m_textureFallbackIndices.load(std::memory_order_acquire) != kNoTextureFallbacks) return;
	// 4x4, one level, uploaded and made shader-ready by the material transfer service like any material texture.
	const auto makeFallback = [&](std::array<uint8_t, 4> texel, const char* name) {
		constexpr uint32_t kExtent = 4u;
		org::TextureDescription desc;
		desc.contentLifetime = rhi::ContentLifetime::Persistent;
		desc.channels = 4;
		desc.format = rhi::Format::R8G8B8A8_UNorm;
		desc.hasSRV = true;
		desc.generateMipMaps = false;
		desc.imageDimensions.push_back({ kExtent, kExtent, kExtent * 4u, kExtent * kExtent * 4u });
		auto bytes = std::make_shared<std::vector<uint8_t>>();
		bytes->reserve(kExtent * kExtent * 4u);
		for (uint32_t texelIndex = 0; texelIndex < kExtent * kExtent; ++texelIndex)
			bytes->insert(bytes->end(), texel.begin(), texel.end());
		return textureFactory.CreateMaterialResidentPixelBuffer(
			std::move(desc), TextureFactory::TextureInitialData::FromBytes({ std::move(bytes) }), name, 1u);
	};
	m_whiteFallbackTexture = makeFallback({ 255u, 255u, 255u, 255u }, "Material Fallback White");
	m_flatNormalFallbackTexture = makeFallback({ 128u, 128u, 255u, 128u }, "Material Fallback Flat Normal");
	const uint64_t white = m_whiteFallbackTexture->GetSRVInfo(0).slot.index;
	const uint64_t flatNormal = m_flatNormalFallbackTexture->GetSRVInfo(0).slot.index;
	m_textureFallbackIndices.store(white | (flatNormal << 32u), std::memory_order_release);
	// Materials built before now bound no fallbacks.
	RedirtyAllMaterials();
}

void MaterialManager::AppendTextureDisplayRequirements(
	const Material& material, std::vector<br::render::ArtifactRequirement>& requirements) {
	const auto quality = material.Technique().alphaTest
		? br::render::TextureDisplayQuality::AlphaCoverage
		: br::render::TextureDisplayQuality::AnyImage;
	for (const auto& texture : CollectMaterialTextureAssets(material)) {
		const auto streamingTextureID = texture ? texture->GetStreamingTextureID() : 0u;
		// Unstreamed textures never pass through the binding publication boundary.
		if (streamingTextureID == 0u) continue;
		const auto address = br::render::TextureDisplayGateAddress(streamingTextureID, quality);
		if (std::ranges::any_of(requirements, [&](const auto& existing) { return existing.key == address; })) continue;
		requirements.push_back(br::render::LatestAtLeast(address, 1u, br::render::ArtifactReadiness::CpuReady));
	}
}

void br::render::AppendTextureDisplayRequirements(
	const Material& material, std::vector<ArtifactRequirement>& requirements) {
	MaterialManager::AppendTextureDisplayRequirements(material, requirements);
}

br::render::MaterialUsageCapture MaterialManager::CaptureMaterialUsage(
	Material& material, unsigned int count, bool refreshTextureBindings) {
	if (!m_descriptorService) {
		throw std::runtime_error("MaterialManager: descriptor service unavailable while capturing material usage");
	}
	// No manager state is read here beyond the descriptor service, which is
	// installed once during startup: everything else comes from the Material
	// itself. This used to serialize against the whole acceptance-domain flush.
	// Each template admits its material separately, so captures of one material
	// can run concurrently; the refresh rewrites the material's descriptor tuple.
	static std::array<std::mutex, 64> captureStripes;
	std::scoped_lock captureLock(captureStripes[material.GetMaterialID() % captureStripes.size()]);
	const auto fallbacks = TextureFallbacks();
	if (refreshTextureBindings) material.RefreshTextureBindings(m_descriptorService.get(), fallbacks);
	br::render::MaterialUsageCapture capture{};
	auto& entry = capture.entry;
	entry.materialID = material.GetMaterialID();
	entry.count = count;
	entry.base = CaptureMaterialData(material);
	entry.bindings = BuildMaterialBindingEntries(material, *m_descriptorService, fallbacks);
	entry.alphaTest = material.Technique().alphaTest;
	entry.techniqueRasterFlags = static_cast<uint32_t>(material.Technique().rasterFlags);
	entry.techniqueBlend = material.Technique().alphaBlend;
	entry.programSource = material.GetProgramSource();
	entry.graphSource = material.GetGraphSource();
	entry.name = material.GetName();
	capture.textureServiceInputs = CollectMaterialTextureAssets(material);
	entry.retainedTextureResources = CollectMaterialTextureResources(material);
	entry.textureBindings.reserve(capture.textureServiceInputs.size());
	for (const auto& texture : capture.textureServiceInputs) {
		if (!texture) continue;
		const auto binding = texture->GetPublishedBindingSnapshot();
		if (texture->GetStreamingTextureID() == 0 || binding.bindingRevision == 0 ||
			!binding.image || !binding.image->HasValidBackingResource()) continue;
		const auto imageIndex = binding.image && binding.image->HasValidBackingResource()
			? binding.image->GetSRVInfo(0).slot.index : UINT32_MAX;
		entry.textureBindings.push_back({
			texture->GetStreamingTextureID(), binding.bindingRevision, imageIndex,
			texture->SamplerDescriptorIndex(*m_descriptorService) });
	}
	return capture;
}

std::shared_ptr<const br::render::MaterialUsageReservation>
MaterialManager::ReserveMaterialUsage(
	const std::vector<br::render::MaterialUsageCapture>& captures) {
	struct ReservedEntry {
		br::render::MaterialUsageBatchEntry entry;
		std::uint32_t slot = 0;
		std::weak_ptr<Material> source;
	};
	struct ReservedBindings {
		std::uint32_t materialID = 0;
		std::vector<std::uint64_t> bindingIDs;
		std::vector<std::uint32_t> streamingTextureIDs;
	};
	auto result = std::make_shared<br::render::PublishedMaterialUsageBatch>();
	std::vector<ReservedBindings> reserved;
	std::vector<ReservedEntry> entries;
	{
		// Registry only. RegisterTextureBinding used to run inside this lock,
		// which held it across another subsystem's locks for every texture of
		// every captured material.
		RegistryLock registryLock(m_registryMutex);
		std::unordered_set<std::uint32_t> materialIDs;
		for (const auto& capture : captures) {
			const auto& entry = capture.entry;
			if (entry.materialID == 0 || entry.count == 0 ||
				!materialIDs.insert(entry.materialID).second) return {};
			const auto existing = m_materialIDSlotMapping.find(entry.materialID);
			const auto current = existing != m_materialIDSlotMapping.end() &&
				existing->second < m_materialUsageCounts.size()
				? static_cast<std::uint64_t>(m_materialUsageCounts[existing->second]) : 0u;
			const auto pending = m_pendingMaterialUsageCounts[entry.materialID];
			if (current + pending + entry.count >
				(std::numeric_limits<unsigned int>::max)()) return {};
		}
		reserved.reserve(captures.size());
		entries.reserve(captures.size());
		result->materialSlots.reserve(captures.size());
		for (const auto& capture : captures) {
			const auto& entry = capture.entry;
			const auto existing = m_materialIDSlotMapping.find(entry.materialID);
			const bool alreadyResident = existing != m_materialIDSlotMapping.end() &&
				existing->second < m_materialUsageCounts.size() &&
				m_materialUsageCounts[existing->second] != 0u;
			if (existing == m_materialIDSlotMapping.end())
				m_materialReservationOwnedIDs.insert(entry.materialID);
			const auto slot = GetMaterialSlotLocked(entry.materialID, entry.base);
			m_pendingMaterialUsageCounts[entry.materialID] += entry.count;
			entries.push_back({ entry, slot, capture.source });
			result->materialSlots.emplace_back(entry.materialID, slot);
			ReservedBindings material{ .materialID = entry.materialID };
			if (alreadyResident || !m_textureStreamingManager) {
				reserved.push_back(std::move(material));
				continue;
			}
			const bool alphaTested =
				entry.alphaTest;
			for (const auto& texture : capture.textureServiceInputs) {
				if (!texture || texture->GetStreamingTextureID() == 0u) continue;
				const auto bindingID = m_textureStreamingManager->RegisterTextureBinding(
					texture, {}, "material-reservation:" + std::to_string(entry.materialID),
					TextureStreamingBindingOptions{
						.requiresExactGraphPublication = true,
						.alphaTested = alphaTested });
				if (bindingID == 0u) continue;
				material.bindingIDs.push_back(bindingID);
				material.streamingTextureIDs.push_back(texture->GetStreamingTextureID());
			}
			reserved.push_back(std::move(material));
		}
		std::ranges::sort(result->materialSlots);
	}
	auto weakLifetime = std::weak_ptr<void>(m_reservationLifetime);
	return std::make_shared<br::render::MaterialUsageReservation>(
		result,
		[this, weakLifetime, entries = std::move(entries),
			reserved = std::move(reserved)](bool commit) mutable {
			if (weakLifetime.expired()) return !commit;
			// Commit runs in the graph's acceptance callback on
			// TaskDomain::MaterialAcceptance; rollback can run anywhere, so it
			// takes the registry lock for the counts it unwinds.
			RegistryLock registryLock(m_registryMutex);
			if (!commit) {
				if (m_textureStreamingManager) {
					for (const auto& material : reserved)
						m_textureStreamingManager->UnregisterTextureBindings(material.bindingIDs);
				}
				for (const auto& reservedEntry : entries) {
					const auto materialID = reservedEntry.entry.materialID;
					auto pending = m_pendingMaterialUsageCounts.find(materialID);
					if (pending != m_pendingMaterialUsageCounts.end()) {
						pending->second -= reservedEntry.entry.count;
						if (pending->second == 0) m_pendingMaterialUsageCounts.erase(pending);
					}
					const auto mapping = m_materialIDSlotMapping.find(materialID);
					if (!m_pendingMaterialUsageCounts.contains(materialID) &&
						mapping != m_materialIDSlotMapping.end() &&
						mapping->second < m_materialUsageCounts.size() &&
						m_materialUsageCounts[mapping->second] == 0 &&
						m_materialReservationOwnedIDs.erase(materialID) != 0) {
						// Authoring state: hand the reset to the acceptance domain
						// rather than writing it from whatever thread released
						// the reservation.
						m_slotsNeedingSignatureReset.push(mapping->second);
						// Freed after the mutations already posted, which may include this material's retirement from
						// DecrementMaterialUsageCount (stage 2d): a new owner must not take the slot before it ran.
						PostMaterialMutation([this, slot = mapping->second] { ReleaseRetiredMaterialSlot(slot); });
						m_materialIDSlotMapping.erase(mapping);
					}
				}
				basic_telemetry::AddCounter("SARP.Material.UsageReservation.Cancelled");
				return true;
			}
			for (const auto& reservedEntry : entries) {
				const auto mapping = m_materialIDSlotMapping.find(reservedEntry.entry.materialID);
				const auto pending = m_pendingMaterialUsageCounts.find(reservedEntry.entry.materialID);
				if (mapping == m_materialIDSlotMapping.end() || mapping->second != reservedEntry.slot ||
					pending == m_pendingMaterialUsageCounts.end() ||
					pending->second < reservedEntry.entry.count ||
					reservedEntry.slot >= m_materialUsageCounts.size() ||
					m_materialUsageCounts[reservedEntry.slot] >
						(std::numeric_limits<unsigned int>::max)() - reservedEntry.entry.count) return false;
			}
			std::vector<std::pair<std::uint32_t, std::weak_ptr<Material>>> admittedSources;
			for (const auto& reservedEntry : entries) {
				const auto& entry = reservedEntry.entry;
				auto pending = m_pendingMaterialUsageCounts.find(entry.materialID);
				pending->second -= entry.count;
				if (pending->second == 0) m_pendingMaterialUsageCounts.erase(pending);
				const bool firstUse = m_materialUsageCounts[reservedEntry.slot] == 0;
				m_materialUsageCounts[reservedEntry.slot] += entry.count;
				m_materialReservationOwnedIDs.erase(entry.materialID);
				if (firstUse) {
					if (!reservedEntry.source.expired()) admittedSources.emplace_back(entry.materialID, reservedEntry.source);
					m_trackedMaterialTextures[entry.materialID] = entry.retainedTextureResources;
					++m_trackedTexturesRevision;
					const auto sourceRevision = ++m_materialRowSourceRevisions[entry.materialID];
					if (!ApplyMaterialRowArtifactLocked({ entry.materialID, reservedEntry.slot, sourceRevision,
						entry.base, entry.bindings, entry.programSource,
						entry.name, entry.techniqueRasterFlags, entry.techniqueBlend, entry.graphSource })) return false;
				}
			}
			for (auto& material : reserved) {
				if (m_materialTextureStreamingBindingIDs.contains(material.materialID)) {
					if (m_textureStreamingManager)
						m_textureStreamingManager->UnregisterTextureBindings(material.bindingIDs);
					continue;
				}
				m_materialTextureStreamingBindingIDs[material.materialID] =
					std::move(material.bindingIDs);
				m_materialTextureStreamingTextureIDs[material.materialID] =
					std::move(material.streamingTextureIDs);
			}
			basic_telemetry::AddCounter("SARP.Material.UsageReservation.Committed");
			registryLock.Unlock();
			// Posted: a retirement of an earlier use may still be queued, and it erases the material's registration.
			if (!admittedSources.empty()) {
				PostMaterialMutation([this, admittedSources = std::move(admittedSources)] {
					for (const auto& [materialID, source] : admittedSources) m_ingestedMaterialSourcesByID[materialID] = source;
				});
			}
			// Not here: a commit costs far more than this admission, and a load accepts about a thousand of them one after another on this
			// domain, which the texture image table's acceptance waits on too. One commit takes in all that were accepted before it runs.
			ScheduleGpuVisibleSnapshotCommit(true);
			return true;
		});
}

MaterialTextureStreamingReadinessStats MaterialManager::GetMaterialTextureStreamingReadinessStats() const {
	MaterialTextureStreamingReadinessStats stats = m_textureStreamingManager
		? m_textureStreamingManager->GetTextureStreamingReadinessStats()
		: MaterialTextureStreamingReadinessStats{};
	// Program rows whose textures have had no footprint yet still hold their bootstrap mips.
	if (m_textureStreamingManager && m_programTable && IsMaterialTextureStreamingEnabledSetting()) {
		stats.pendingDemandTextureCount += m_programTable->AwaitingFootprintRows();
	}
	return stats;
}

bool MaterialManager::ApplyMaterialRowArtifact(const br::render::MaterialRowArtifact& row) {
	// Reached from the row reservation's acceptance callback, which the graph
	// dispatches on TaskDomain::MaterialAcceptance.
	RegistryLock registryLock(m_registryMutex);
	// Superseded: a newer source revision of the row was applied first, by a usage reservation's first-use commit
	// (CreateMaterialUsageReservation), which applies its own capture of the material directly. The newest revision wins: this
	// older artifact retires without applying, and the material is dirtied again, so a flush compares its current content with
	// the row now applied and submits a row only where they differ.
	if (const auto current = m_materialRowSourceRevisions.find(row.materialID);
		current != m_materialRowSourceRevisions.end() && current->second > row.sourceRevision) {
		basic_telemetry::AddCounter("SARP.Material.RowApplySuperseded");
		m_rowsSuperseded.fetch_add(1, std::memory_order_relaxed);
		registryLock.Unlock();
		RedirtyMaterial(row.materialID);
		return true;
	}
	return ApplyMaterialRowArtifactLocked(row);
}

void MaterialManager::RedirtyMaterial(uint32_t materialID) {
	if (OnMaterialAcceptanceDomain()) {
		if (m_dirtyMaterialIDSet.insert(materialID).second) m_dirtyMaterialIDs.push_back(materialID);
		ScheduleDirtyMaterialFlush();
		return;
	}
	PostMaterialMutation([this, materialID] {
		if (m_dirtyMaterialIDSet.insert(materialID).second) m_dirtyMaterialIDs.push_back(materialID);
	});
}

bool MaterialManager::ApplyMaterialRowArtifactLocked(const br::render::MaterialRowArtifact& row) {
	// The slot and usage-count reads below are registry state, so the caller
	// holds m_registryMutex. It must not drain posted mutations here: those
	// take that same lock, which is not recursive.
	MaterialAcceptanceScope acceptance;
	const auto expected = m_materialRowSourceRevisions.find(row.materialID);
	if (expected == m_materialRowSourceRevisions.end()) {
		basic_telemetry::AddCounter("SARP.Material.RowApplyRejected.MissingSource");
		NoteRowRefused(row, "MissingSource");
		return false;
	}
	if (expected->second != row.sourceRevision) {
		basic_telemetry::AddCounter("SARP.Material.RowApplyRejected.StaleSource");
		NoteRowRefused(row, "StaleSource");
		return false;
	}
	const auto slot = m_materialIDSlotMapping.find(row.materialID);
	if (slot == m_materialIDSlotMapping.end() || slot->second != row.materialSlot) {
		basic_telemetry::AddCounter("SARP.Material.RowApplyRejected.SlotMismatch");
		NoteRowRefused(row, "SlotMismatch");
		return false;
	}
	if (row.materialSlot >= m_materialUsageCounts.size() || m_materialUsageCounts[row.materialSlot] == 0u) {
		basic_telemetry::AddCounter("SARP.Material.RowApplyRejected.NotLive");
		NoteRowRefused(row, "NotLive");
		return false;
	}
	// The slot's allocation queued its reset before this row could name the slot. A usage reservation's commit can get here before
	// any drain: a reset taken after the row would mark the applied row absent, and the program's coverage would then never reach
	// the GPU (SetSlotCoverage journals only a valid row), so rays would keep the description's: a blended graph material opaque.
	DrainSlotSignatureResets();
	if (row.materialSlot >= m_materialUploadSignatures.size())
		m_materialUploadSignatures.resize(static_cast<std::size_t>(row.materialSlot) + 1u);
	auto& signature = m_materialUploadSignatures[row.materialSlot];
	signature.materialData = row.base;
	signature.bindings = row.bindings;
	signature.valid = true;
	// The row carries its material's technique: a first use through a usage reservation applies the row before the material
	// is active (m_activeMaterialsByID), so the active material cannot supply it.
	signature.techniqueRasterFlags = row.techniqueRasterFlags;
	signature.techniqueBlend = row.techniqueBlend;
	const auto coverageDescription = MaterialDescriptionRow(row.programSource, row.graphSource);
	signature.descriptionCoverageUvSet = br::render::DescriptionCoverageUvSet(coverageDescription, row.base.materialFlags);
	signature.descriptionCoverageOpacityChannel = br::render::DescriptionCoverageOpacityChannel(coverageDescription);
	UpdateRowRasterKeys(row.materialSlot);
	JournalMaterialRow(row.materialSlot);
	m_rowsApplied.fetch_add(1, std::memory_order_relaxed);
	if (m_programTable) m_programTable->SetRowMaterial(row.materialSlot, row.materialID);
	OfferRowToContentPrograms(row);
	++m_materialRowsAppliedSinceGraphSnapshot;
	basic_telemetry::AddCounter("SARP.Material.RowApplyAccepted");
	basic_telemetry::SetGauge("SARP.Material.RowApplyAccepted.MaxSlot",
		static_cast<std::int64_t>(row.materialSlot));
	// Row acceptance only dirties the aggregate material snapshot. Forcing a
	// graph request here caused the single RendererState lane to alternate a
	// partial table commit with each cooperative acceptance-mailbox slice during
	// bulk import. The commit's bounded quiet-window still guarantees progress,
	// while allowing rows from several slices to share one immutable snapshot.
	ScheduleGpuVisibleSnapshotCommit(false);
	return true;
}

void MaterialManager::UpdateMaterialDataBuffer(Material& material) {
	if (OnMaterialAcceptanceDomain()) {
		FlushDirtyMaterial(material);
		return;
	}
	// Flushing builds constant buffers, journals a row and submits to the graph;
	// it belongs to the acceptance domain. Mark dirty and let the flush pick it
	// up rather than performing that work on the caller's thread.
	MarkMaterialDirty(material);
}

void MaterialManager::FlushDirtyMaterial(Material& material, bool refreshTextureBindings) {
	ZoneScopedN("MaterialManager::FlushDirtyMaterial");
	ZoneValue(material.GetMaterialID());
	const unsigned int materialSlot = GetMaterialSlot(material.GetMaterialID());
	// Collected once and reused for the change test, the binding registration and
	// the graph requirements below. Each of those used to walk the material's
	// textures again, so a single flush built this list three times.
	const auto textureAssets = CollectMaterialTextureAssets(material);
	const bool textureAssetsChanged = MaterialTextureAssetBindingsChanged(material, textureAssets);
	const bool refreshedTextures = refreshTextureBindings || textureAssetsChanged;
	if (textureAssetsChanged) {
		{
			// Untracking reads the stored binding IDs and ignores the asset list,
			// so there is nothing to collect for it.
			ZoneScopedN("MaterialManager::FlushDirtyMaterial::UntrackTextureBindings");
			UntrackMaterialTextureAssets(material.GetMaterialID());
		}
		{
			ZoneScopedN("MaterialManager::FlushDirtyMaterial::TrackTextureBindings");
			TrackMaterialTextureAssets(material.GetMaterialID(), textureAssets,
				material.Technique().alphaTest,
				1);
		}
	}

	MaterialData materialData{};
	std::vector<::org::materials::MaterialBindingSpanEntry> bindings;
	{
		ZoneScopedN("MaterialManager::FlushDirtyMaterial::BuildMaterialCBs");
		{
			ZoneScopedN("MaterialManager::FlushDirtyMaterial::RefreshTextureBindings");
			material.RefreshTextureBindings(m_descriptorService.get(), TextureFallbacks());
		}
		{
			ZoneScopedN("MaterialManager::FlushDirtyMaterial::BuildMaterialCBs::Base");
			materialData = CaptureMaterialData(material);
		}
		{
			ZoneScopedN("MaterialManager::FlushDirtyMaterial::BuildMaterialCBs::Bindings");
			if (!m_descriptorService) {
				throw std::runtime_error("MaterialManager: descriptor service unavailable while publishing material data");
			}
			bindings = BuildMaterialBindingEntries(material, *m_descriptorService, TextureFallbacks());
		}
	}
	if (materialSlot >= m_materialUploadSignatures.size()) {
		ZoneScopedN("MaterialManager::FlushDirtyMaterial::ResizeSignatures");
		m_materialUploadSignatures.resize(static_cast<size_t>(materialSlot) + 1u);
	}

	auto& signature = m_materialUploadSignatures[materialSlot];
	bool dataChanged = false;
	{
		ZoneScopedN("MaterialManager::FlushDirtyMaterial::CompareUploadSignature");
		dataChanged =
			!signature.valid ||
			!BytewiseEqual(signature.materialData, materialData) ||
			signature.bindings != bindings;
	}
	// ToCacheDescription copies every texture path, name and UV set of the
	// material. Its only consumers are the diagnostic blocks below, all of which
	// are inert in a normal run, so it is built only when one of them can fire.
	// A material identified as an atlas-height material purely by its height-map
	// path, with no trace filter configured, now skips an spdlog::info line it
	// used to emit; nothing else changes.
	const bool materialDiagnosticsPossible =
		!MaterialTextureTraceFilter().empty() ||
		materialData.objectSurfaceSamplingMode ==
			static_cast<std::uint32_t>(ObjectSurfaceSamplingMode::AtlasBakedHeight) ||
		(materialData.geometricDisplacementEnabled != 0u &&
			(materialData.materialFlags & MaterialFlags::MATERIAL_TERRAIN) == 0u);
	const auto descForAtlasDebug = materialDiagnosticsPossible
		? material.ToCacheDescription() : MaterialDescription{};
	if (ShouldTraceMaterialTexture(descForAtlasDebug.baseColor.sourcePath) ||
		ShouldTraceMaterialTexture(descForAtlasDebug.normal.sourcePath)) {
		auto textureState = [](const std::shared_ptr<TextureAsset>& texture) {
			if (!texture) {
				return std::string("texture=null");
			}
			const auto published = texture->GetPublishedBindingSnapshot();
			const auto prepared = texture->PreparedImagePtr();
			const auto streaming = texture->GetStreamingState();
			const auto pending = texture->GetPendingDebugInfo();
			const auto srv = [](const std::shared_ptr<org::PixelBuffer>& image) {
				return image && image->HasValidBackingResource()
					? image->GetSRVInfo(0).slot.index
					: UINT32_MAX;
			};
			return fmt::format(
				"streamingID={} bindingRevision={} publishedRevision={} publishedResource={} publishedSrv={} "
				"preparedResource={} preparedSrv={} residentTopMip={} requestedTopMip={} pendingTopMip={} "
				"usable={} fallback={} pendingWork={} processing={} reload={} directStorage={} "
				"initialData='{}' loadPath={} uploadPath={}",
				texture->GetStreamingTextureID(),
				texture->GetBindingRevision(),
				published.bindingRevision,
				published.image ? published.image->GetGlobalResourceID() : 0u,
				srv(published.image),
				prepared ? prepared->GetGlobalResourceID() : 0u,
				srv(prepared),
				streaming.residency.residentTopMip,
				streaming.requestedTopMip,
				streaming.pendingTopMip,
				texture->HasUsableImage(),
				texture->IsUsingFallbackImage(),
				texture->HasPendingUploadWork(),
				pending.processingState,
				pending.reloadState,
				pending.directStorageState,
				pending.initialData,
				pending.loadPath,
				pending.uploadPath);
		};
		spdlog::info(
			"SARP material texture trace: materialID={} slot={} name='{}' dataChanged={} refreshedTextures={} "
			"flags=0x{:x} blend={} baseFactor=({},{},{},{}) baseChannels=({},{},{},{}) "
			"baseUv={} normalUv={} basePath='{}' baseCB=(descriptor={},sampler={},streamingID={}) baseState=[{}] "
			"normalPath='{}' normalCB=(descriptor={},streamingID={}) normalState=[{}]",
			material.GetMaterialID(),
			materialSlot,
			descForAtlasDebug.name,
			dataChanged,
			refreshedTextures,
			materialData.materialFlags,
			material.Technique().BlendBits(),
			materialData.baseColorFactor.x,
			materialData.baseColorFactor.y,
			materialData.baseColorFactor.z,
			materialData.baseColorFactor.w,
			materialData.baseColorChannels.x,
			materialData.baseColorChannels.y,
			materialData.baseColorChannels.z,
			materialData.baseColorChannels.w,
			materialData.baseColorUvSetIndex,
			materialData.normalUvSetIndex,
			descForAtlasDebug.baseColor.sourcePath,
			materialData.baseColorTextureIndex,
			materialData.baseColorSamplerIndex,
			materialData.baseColorStreamingTextureID,
			textureState(descForAtlasDebug.baseColor.texture),
			descForAtlasDebug.normal.sourcePath,
			materialData.normalTextureIndex,
			materialData.normalStreamingTextureID,
			textureState(descForAtlasDebug.normal.texture));

		const auto& readbackPath = MaterialTextureReadbackPath();
		const auto& baseTexture = descForAtlasDebug.baseColor.texture;
		if (ShouldTraceMaterialTexture(descForAtlasDebug.baseColor.sourcePath) && baseTexture) {
			m_traceBaseColorTexture = baseTexture;
		}
		if (!readbackPath.empty() &&
			ShouldTraceMaterialTexture(descForAtlasDebug.baseColor.sourcePath) &&
			baseTexture &&
			baseTexture->GetStreamingState().residency.residentTopMip == 0u) {
			const auto published = baseTexture->GetPublishedBindingSnapshot().image;
			if (published && published->HasValidBackingResource()) {
				const uint64_t resourceID = published->GetGlobalResourceID();
				if (m_requestTextureReadback && m_traceReadbackResourceIDs.insert(resourceID).second) {
					spdlog::info(
						"SARP material texture trace: requesting published base-color readback resource={} path='{}'.",
						resourceID,
						descForAtlasDebug.baseColor.sourcePath);
					m_requestTextureReadback(
						published,
						readbackPath,
						[resourceID, readbackPath]() {
							spdlog::info(
								"SARP material texture trace: completed published base-color readback resource={} output='{}'.",
								resourceID,
								org::PathText(readbackPath));
						});
				}
			}
		}
	}
	const bool isObjectReyesAtlasHeightMaterial =
		descForAtlasDebug.heightMap.sourcePath.find("object_reyes_atlas_height") != std::string::npos ||
		descForAtlasDebug.heightMap.uvSetName == "__object_reyes_atlas_height" ||
		materialData.objectSurfaceSamplingMode == static_cast<std::uint32_t>(ObjectSurfaceSamplingMode::AtlasBakedHeight);
	if ((dataChanged || textureAssetsChanged) && m_rendererStateRequests) {
		auto input = std::make_shared<br::render::MaterialRowInput>();
		input->materialID = material.GetMaterialID();
		input->materialSlot = materialSlot;
		input->sourceRevision = ++m_materialRowSourceRevisions[input->materialID];
		input->base = materialData;
		input->bindings = bindings;
		auto row = std::make_shared<br::render::MaterialRowArtifact>();
		row->materialID = input->materialID;
		row->materialSlot = input->materialSlot;
		row->sourceRevision = input->sourceRevision;
		row->base = input->base;
		row->bindings = input->bindings;
		row->programSource = material.GetProgramSource();
		row->graphSource = material.GetGraphSource();
		row->name = material.GetName();
		row->techniqueRasterFlags = static_cast<uint32_t>(material.Technique().rasterFlags);
		row->techniqueBlend = material.Technique().alphaBlend;
		const auto weakLifetime = std::weak_ptr<void>(m_reservationLifetime);
		input->reservation = std::make_shared<br::render::MaterialRowReservation>(
			row, [this, weakLifetime, row](bool commit) {
				if (weakLifetime.expired()) return !commit;
				if (!commit) {
					basic_telemetry::AddCounter("SARP.Material.RowReservation.Cancelled");
					return true;
				}
				const bool applied = ApplyMaterialRowArtifact(*row);
				basic_telemetry::AddCounter(applied
					? "SARP.Material.RowReservation.Committed"
					: "SARP.Material.RowReservation.CommitFailed");
				return applied;
			});
		// A material row must not publish ahead of the textures it references.
		// This edge is what makes that the graph's job: the row stays Blocked
		// until every referenced binding reaches UploadSubmitted, and the graph
		// re-queues the row by itself when a binding publishes a newer version,
		// so no texture-to-material dirty propagation is needed.
		//
		// LatestAtLeast rather than Exact, for the reason the static-import path
		// documents: a texture successor can be published between this capture
		// and admission, and an unleased exact requirement would then name a
		// reclaimed version forever. The descriptor indices in the row are
		// verified against the selected binding by the producer.
		std::vector<br::render::ArtifactRequirement> bindingRequirements;
		std::unordered_set<std::uint32_t> requiredStreamingTextureIDs;
		for (const auto& texture : textureAssets) {
			if (!texture) continue;
			const auto streamingTextureID = texture->GetStreamingTextureID();
			// A texture with no streaming ID is not registered for streaming and
			// will never publish a binding, so requiring one would block forever.
			// Every texture that does have one had a binding registered by
			// TrackMaterialTextureAssets, so a binding is guaranteed to arrive.
			if (streamingTextureID == 0u) continue;
			if (!requiredStreamingTextureIDs.insert(streamingTextureID).second) continue;
			// Deliberately not skipped when no binding has been published yet:
			// that is exactly the case this gate exists for. A minimum of 1 means
			// "any published binding", so a material whose textures have not
			// loaded stays Blocked instead of publishing against nothing.
			const auto binding = texture->GetPublishedBindingSnapshot();
			bindingRequirements.push_back(br::render::LatestAtLeast(
				br::render::ArtifactAddress{
					br::render::ArtifactKind::TextureBinding, streamingTextureID, 0 },
				(std::max<std::uint64_t>)(binding.bindingRevision, 1u),
				br::render::ArtifactReadiness::UploadSubmitted));
		}
		basic_telemetry::Record("SARP.Material.RowTextureDependencies",
			static_cast<std::uint64_t>(bindingRequirements.size()));
		std::uint64_t fingerprint = 1469598103934665603ull;
		const auto mix = [&fingerprint](const auto& value) {
			for (const auto byte : std::as_bytes(std::span(&value, 1))) {
				fingerprint ^= static_cast<std::uint8_t>(byte);
				fingerprint *= 1099511628211ull;
			}
		};
		mix(input->base);
		for (const auto& binding : input->bindings) mix(binding);
		fingerprint ^= input->sourceRevision;
		// The requirement set is part of the request's identity: two requests for
		// the same revision with different texture closures are a conflict, not a
		// duplicate, and the graph rejects a mismatched recipe on that basis.
		for (const auto& requirement : bindingRequirements) {
			fingerprint ^= requirement.key.primaryID + 0x9e3779b97f4a7c15ull +
				(fingerprint << 6u) + (fingerprint >> 2u);
			fingerprint ^= requirement.minimumRevision + 0x9e3779b97f4a7c15ull +
				(fingerprint << 6u) + (fingerprint >> 2u);
		}
		if (!fingerprint) fingerprint = 1;
		const auto materialID = input->materialID;
		const auto sourceRevision = input->sourceRevision;
		auto payload = br::render::ArtifactPayload::Make<br::render::MaterialRowInput>(std::move(input));
		const bool graphRowRequested = static_cast<bool>(m_rendererStateRequests->SubmitLatest({
			{ br::render::ArtifactKind::Material, materialID, 0 }, sourceRevision,
			std::move(bindingRequirements), std::move(payload), fingerprint }));
		if (!graphRowRequested) {
			basic_telemetry::AddCounter("SARP.Material.RowRequestRejected");
		} else {
			basic_telemetry::AddCounter("SARP.Material.RowRequestAccepted");
			m_rowRequestsAccepted.fetch_add(1, std::memory_order_relaxed);
			m_lastRequestedRowMaterial.store(materialID, std::memory_order_relaxed);
			basic_telemetry::SetGauge("SARP.Material.RowRequestAccepted.MaxSlot",
				static_cast<std::int64_t>(materialSlot));
		}
	}
	if (isObjectReyesAtlasHeightMaterial && (dataChanged || refreshedTextures)) {
		static std::atomic<std::uint32_t> loggedAtlasPublications{ 0 };
		const auto logIndex = loggedAtlasPublications.fetch_add(1, std::memory_order_relaxed);
		if (logIndex < 4096u) {
			const auto* heightTexture = descForAtlasDebug.heightMap.texture.get();
			spdlog::info(
				"SARP Object Reyes atlas material publication: id={} slot={} name='{}' base='{}' atlas='{}' dataChanged={} refreshedTextures={} heightIndex={} heightSampler={} heightUv={} heightScale={} geom=[{},{}] geometric={} fallbackHeight={} usableHeight={} objectSurfaceMode={} flags=0x{:x} blend={} rasterFlags=0x{:x}.",
				material.GetMaterialID(),
				materialSlot,
				descForAtlasDebug.name,
				descForAtlasDebug.baseColor.sourcePath,
				descForAtlasDebug.heightMap.sourcePath,
				dataChanged ? 1 : 0,
				refreshedTextures ? 1 : 0,
				materialData.heightMapIndex,
				materialData.heightSamplerIndex,
				materialData.heightUvSetIndex,
				materialData.heightMapScale,
				materialData.geometricDisplacementMin,
				materialData.geometricDisplacementMax,
				materialData.geometricDisplacementEnabled,
				heightTexture ? heightTexture->IsUsingFallbackImage() : false,
				heightTexture ? heightTexture->HasUsableImage() : false,
				materialData.objectSurfaceSamplingMode,
				materialData.materialFlags,
				material.Technique().BlendBits(),
				static_cast<std::uint32_t>(material.Technique().rasterFlags));
		}
	}
	if (dataChanged || textureAssetsChanged) {
		if (materialData.geometricDisplacementEnabled != 0u &&
			(materialData.materialFlags & MaterialFlags::MATERIAL_TERRAIN) == 0u) {
			static std::atomic<std::uint32_t> loggedGeometricMaterials{ 0 };
			const auto logIndex = loggedGeometricMaterials.fetch_add(1, std::memory_order_relaxed);
			const auto& desc = descForAtlasDebug;
			const bool forceAtlasHeightLog =
				desc.heightMap.sourcePath.find("object_reyes_atlas_height") != std::string::npos ||
				desc.heightMap.uvSetName == "__object_reyes_atlas_height";
			if (logIndex < 128u || forceAtlasHeightLog) {
				const auto* heightTexture = desc.heightMap.texture.get();
				spdlog::info(
					"SARP material upload: non-terrain geometric material id={} slot={} name='{}' base='{}' height='{}' flags=0x{:x} blend={} rasterFlags=0x{:x} baseIndex={} baseSampler={} normalIndex={} mrIndex=({}, {}) aoIndex={} heightIndex={} heightSampler={} heightUv={} heightChannel={} heightScale={} geomMin={} geomMax={} fallbackHeight={} usableHeight={} reyesUvDensity=({}, {}) objectSurfaceMode={} objectSurfaceDensity={}",
					material.GetMaterialID(),
					materialSlot,
					desc.name,
					desc.baseColor.sourcePath,
					desc.heightMap.sourcePath,
					materialData.materialFlags,
					material.Technique().BlendBits(),
					static_cast<std::uint32_t>(material.Technique().rasterFlags),
					materialData.baseColorTextureIndex,
					materialData.baseColorSamplerIndex,
					materialData.normalTextureIndex,
					materialData.metallicTextureIndex,
					materialData.roughnessTextureIndex,
					materialData.aoMapIndex,
					materialData.heightMapIndex,
					materialData.heightSamplerIndex,
					materialData.heightUvSetIndex,
					materialData.heightChannel,
					materialData.heightMapScale,
					materialData.geometricDisplacementMin,
					materialData.geometricDisplacementMax,
					heightTexture ? heightTexture->IsUsingFallbackImage() : false,
					heightTexture ? heightTexture->HasUsableImage() : false,
					materialData.reyesUvDensity.x,
					materialData.reyesUvDensity.y,
					materialData.objectSurfaceSamplingMode,
					materialData.objectSurfaceTexelDensity);
			}
		}
	}

	if (dataChanged || textureAssetsChanged || refreshedTextures) {
		ZoneScopedN("MaterialManager::FlushDirtyMaterial::RefreshTextureUsage");
		RefreshMaterialTextureUsage(material);
	}
}

void MaterialManager::RegisterStreamingTexture(const std::shared_ptr<TextureAsset>& texture, TextureFactory& textureFactory) {
	if (!texture) {
		return;
	}

	if (m_textureStreamingManager) {
		m_textureStreamingManager->EnqueueTextureUploadAdvance(texture, "register_streaming_texture");
	}
}

void MaterialManager::DecrementMaterialUsageCount(const Material& material) {
	const uint32_t materialID = material.GetMaterialID();
	// Registry half: the count, and slot recycling once it reaches zero.
	bool reachedZero = false;
	bool releaseSlot = false;
	unsigned int materialSlot = 0;
	{
		RegistryLock registryLock(m_registryMutex);
		materialSlot = GetMaterialSlotLocked(materialID);
		if (materialSlot < m_materialUsageCounts.size() &&
			m_materialUsageCounts[materialSlot] != 0u) {
			m_materialUsageCounts[materialSlot]--;
			reachedZero = m_materialUsageCounts[materialSlot] == 0u;
		}
		if (reachedZero) {
			// A queued graph admission owns this identity/slot reservation even though
			// the currently published usage reached zero. Recycle it only when that
			// reservation commits or is joined and cancelled.
			if (m_pendingMaterialUsageCounts.contains(materialID)) {
				m_materialReservationOwnedIDs.insert(materialID);
			} else {
				// The slot returns to the free list only after the retirement below has run (ReleaseRetiredMaterialSlot).
				// Freed here, a new owner could take it and have its row applied before a posted retirement journals
				// the zero row and unbinds the program row over it (Materials_Cutover.md stage 2d).
				m_materialIDSlotMapping.erase(materialID);
				releaseSlot = true;
			}
		}
	}
	if (!reachedZero) return;

	// Authoring half: texture tracking, the upload signature and the journal.
	const auto retire = [this, materialID, materialSlot](const Material& target) {
		if (m_programTable) m_programTable->RetireRow(materialSlot, materialID);
		if (materialSlot < m_slotCoverage.size()) m_slotCoverage[materialSlot] = {};
		UpdateMaterialTextureUsage(target, -1);
		UntrackMaterialTextureAssets(materialID);
		if (materialSlot < m_materialUploadSignatures.size()) {
			m_materialUploadSignatures[materialSlot].valid = false;
			JournalMaterialRow(materialSlot);
		}
		m_activeMaterialsByID.erase(materialID);
		m_ingestedMaterialSourcesByID.erase(materialID);
		m_dirtyMaterialIDSet.erase(materialID);
		std::erase(m_dirtyMaterialIDs, materialID);
	};
	if (OnMaterialAcceptanceDomain()) {
		retire(material);
		if (releaseSlot) ReleaseRetiredMaterialSlot(materialSlot);
		return;
	}
	// UpdateMaterialTextureUsage only needs the material's texture list, which
	// the caller owns for the duration of this call, so it is resolved now and
	// the rest is applied on the acceptance domain.
	auto textures = CollectMaterialTextureResources(material);
	PostMaterialMutation([this, materialID, materialSlot, releaseSlot, textures = std::move(textures)] {
		if (!releaseSlot) {
			// The slot stayed with a queued admission (m_materialReservationOwnedIDs). If that admission committed while
			// this waited, the material is live in the slot again and there is nothing to retire.
			RegistryLock registryLock(m_registryMutex);
			const auto mapping = m_materialIDSlotMapping.find(materialID);
			if (mapping != m_materialIDSlotMapping.end() && mapping->second == materialSlot &&
				materialSlot < m_materialUsageCounts.size() && m_materialUsageCounts[materialSlot] != 0u) return;
		}
		if (m_programTable) m_programTable->RetireRow(materialSlot, materialID);
		if (materialSlot < m_slotCoverage.size()) m_slotCoverage[materialSlot] = {};
		auto& tracked = m_trackedMaterialTextures[materialID];
		tracked.clear();
		m_trackedMaterialTextures.erase(materialID);
		++m_trackedTexturesRevision;
		UntrackMaterialTextureAssets(materialID);
		if (materialSlot < m_materialUploadSignatures.size()) {
			m_materialUploadSignatures[materialSlot].valid = false;
			JournalMaterialRow(materialSlot);
		}
		m_activeMaterialsByID.erase(materialID);
		m_ingestedMaterialSourcesByID.erase(materialID);
		m_dirtyMaterialIDSet.erase(materialID);
		std::erase(m_dirtyMaterialIDs, materialID);
		if (releaseSlot) ReleaseRetiredMaterialSlot(materialSlot);
	});
}

void MaterialManager::ReleaseRetiredMaterialSlot(unsigned int materialSlot) {
	// Acceptance domain, after the slot's retirement (unbind, zero row) ran: only now may a new owner take the slot.
	RegistryLock registryLock(m_registryMutex);
	m_freeMaterialSlots.push_back(materialSlot);
}

void MaterialManager::UpdateMaterialTextureUsage(const Material& material, int delta) {
	const uint32_t materialId = material.GetMaterialID();
	if (delta > 0) {
		auto textures = CollectMaterialTextureResources(material);
		m_trackedMaterialTextures[materialId] = std::move(textures);
		++m_trackedTexturesRevision;
		return;
	}

	auto trackedIt = m_trackedMaterialTextures.find(materialId);
	if (trackedIt == m_trackedMaterialTextures.end()) {
		return;
	}

	m_trackedMaterialTextures.erase(trackedIt);
	++m_trackedTexturesRevision;
}

bool MaterialManager::MaterialTextureAssetBindingsChanged(const Material& material) const {
	return MaterialTextureAssetBindingsChanged(material, CollectMaterialTextureAssets(material));
}

bool MaterialManager::MaterialTextureAssetBindingsChanged(const Material& material,
	const std::vector<std::shared_ptr<TextureAsset>>& textureAssets) const {
	std::vector<uint32_t> currentTextureIDs;
	currentTextureIDs.reserve(textureAssets.size());
	for (const auto& texture : textureAssets) {
		if (texture && texture->GetStreamingTextureID() != 0u) currentTextureIDs.push_back(texture->GetStreamingTextureID());
	}
	const auto trackedIt = m_materialTextureStreamingTextureIDs.find(material.GetMaterialID());
	return trackedIt == m_materialTextureStreamingTextureIDs.end() || trackedIt->second != currentTextureIDs;
}

void MaterialManager::UntrackMaterialTextureAssets(std::uint32_t materialID) {
	TrackMaterialTextureAssets(materialID, {}, false, -1);
}

void MaterialManager::TrackMaterialTextureAssets(const Material& material, int delta) {
	TrackMaterialTextureAssets(material.GetMaterialID(),
		CollectMaterialTextureAssets(material),
		material.Technique().alphaTest,
		delta);
}

void MaterialManager::TrackMaterialTextureAssets(
	std::uint32_t materialID,
	const std::vector<std::shared_ptr<TextureAsset>>& textureAssets,
	bool alphaTested,
	int delta) {
	ZoneScopedN("MaterialManager::TrackMaterialTextureAssets");
	ZoneValue(materialID);
	if (delta > 0) {
		if (!m_textureStreamingManager) {
			return;
		}
		std::vector<uint64_t> bindingIDs;
		std::vector<uint32_t> streamingTextureIDs;
		TracyPlot("MaterialManager.TrackedTextureAssetCount", static_cast<int64_t>(textureAssets.size()));
		for (const auto& texture : textureAssets) {
			ZoneScopedN("MaterialManager::TrackMaterialTextureAssets::RegisterBinding");
			ZoneValue(materialID);
			if (!texture) {
				continue;
			}

			const uint32_t streamingTextureID = texture->GetStreamingTextureID();
			if (streamingTextureID == 0u) {
				continue;
			}
			TracyPlot("MaterialManager.RegisterBinding.StreamingTextureID", static_cast<int64_t>(streamingTextureID));
			const uint64_t bindingID = m_textureStreamingManager->RegisterTextureBinding(
				texture,
				{},
				"material:" + std::to_string(materialID),
				TextureStreamingBindingOptions{
					.requiresExactGraphPublication = false,
					.alphaTested = alphaTested,
				});
			if (bindingID != 0u) {
				bindingIDs.push_back(bindingID);
				streamingTextureIDs.push_back(streamingTextureID);
			}
		}
		TracyPlot("MaterialManager.RegisteredBindingCountForMaterial", static_cast<int64_t>(bindingIDs.size()));
		m_materialTextureStreamingBindingIDs[materialID] = std::move(bindingIDs);
		m_materialTextureStreamingTextureIDs[materialID] = std::move(streamingTextureIDs);
		return;
	}

	auto trackedIt = m_materialTextureStreamingBindingIDs.find(materialID);
	if (trackedIt == m_materialTextureStreamingBindingIDs.end()) {
		m_materialTextureStreamingTextureIDs.erase(materialID);
		return;
	}

	if (m_textureStreamingManager) {
		ZoneScopedN("MaterialManager::TrackMaterialTextureAssets::UnregisterBindings");
		m_textureStreamingManager->UnregisterTextureBindings(trackedIt->second);
	}
	m_materialTextureStreamingBindingIDs.erase(trackedIt);
	m_materialTextureStreamingTextureIDs.erase(materialID);
}

void MaterialManager::RefreshMaterialTextureUsage(const Material& material) {
	{
		RegistryLock registryLock(m_registryMutex);
		const auto slotIt = m_materialIDSlotMapping.find(material.GetMaterialID());
		if (slotIt == m_materialIDSlotMapping.end() || slotIt->second >= m_materialUsageCounts.size() ||
			m_materialUsageCounts[slotIt->second] == 0u) {
			return;
		}
	}

	auto currentTextures = CollectMaterialTextureResources(material);
	auto& trackedTextures = m_trackedMaterialTextures[material.GetMaterialID()];
	trackedTextures = std::move(currentTextures);
	++m_trackedTexturesRevision;
}

std::vector<std::shared_ptr<org::Resource>> MaterialManager::CollectActiveMaterialTextureResources() const {
	std::vector<std::shared_ptr<org::Resource>> textures;
	std::unordered_set<uint64_t> seenResourceIds;
	for (const auto& [_, trackedTextures] : m_trackedMaterialTextures) {
		for (const auto& texture : trackedTextures) {
			if (!texture) {
				continue;
			}
			if (seenResourceIds.insert(texture->GetGlobalResourceID()).second) {
				textures.push_back(texture);
			}
		}
	}
	return textures;
}

std::shared_ptr<org::Resource> MaterialManager::ProvideResource(org::ResourceIdentifier const& key) {
	auto it = m_resources.find(key);
	if (it != m_resources.end()) {
		return it->second;
	}
	return m_textureStreamingManager ? m_textureStreamingManager->ProvideResource(key) : nullptr;
}

std::vector<org::ResourceIdentifier> MaterialManager::GetSupportedKeys() {
	std::vector<org::ResourceIdentifier> keys;
	keys.reserve(m_resources.size());
	for (auto const& [key, _] : m_resources) {
		keys.push_back(key);
	}
	if (m_textureStreamingManager) {
		auto streamingKeys = m_textureStreamingManager->GetSupportedKeys();
		keys.insert(keys.end(), streamingKeys.begin(), streamingKeys.end());
	}
	return keys;
}

std::vector<org::ResourceIdentifier> MaterialManager::GetSupportedResolverKeys() {
	std::vector<org::ResourceIdentifier> keys;
	keys.reserve(m_resolvers.size());
	for (auto const& [key, _] : m_resolvers) {
		keys.push_back(key);
	}
	if (m_textureStreamingManager) {
		auto streamingKeys = m_textureStreamingManager->GetSupportedResolverKeys();
		keys.insert(keys.end(), streamingKeys.begin(), streamingKeys.end());
	}
	return keys;
}

std::shared_ptr<org::IResourceResolver> MaterialManager::ProvideResolver(org::ResourceIdentifier const& key) {
	auto it = m_resolvers.find(key);
	if (it != m_resolvers.end()) {
		return it->second;
	}
	return m_textureStreamingManager ? m_textureStreamingManager->ProvideResolver(key) : nullptr;
}

// TODO: C++26 will allow optional references
unsigned int MaterialManager::GetMaterialSlot(unsigned int materialID, std::optional<MaterialData> data) {
	RegistryLock registryLock(m_registryMutex);
	return GetMaterialSlotLocked(materialID, std::move(data));
}

unsigned int MaterialManager::GetMaterialSlotLocked(unsigned int materialID, std::optional<MaterialData> data) {
	ZoneScopedN("MaterialManager::GetMaterialSlot");
	ZoneValue(materialID);
	unsigned int slot;
	{
		ZoneScopedN("MaterialManager::GetMaterialSlot::Lookup");
		auto it = m_materialIDSlotMapping.find(materialID);
		if (it != m_materialIDSlotMapping.end()) {
			TracyPlot("MaterialManager.GetMaterialSlot.Existing", int64_t{ 1 });
			slot = it->second;
			return slot;
		}
	}
	TracyPlot("MaterialManager.GetMaterialSlot.Existing", int64_t{ 0 });
	slot = AllocateMaterialSlotLocked();
	{
		ZoneScopedN("MaterialManager::GetMaterialSlot::StoreMapping");
		m_materialIDSlotMapping[materialID] = slot;
	}
	return slot;
}

unsigned int MaterialManager::AllocateMaterialSlotLocked() {
	unsigned int slot;
	if (!m_freeMaterialSlots.empty()) {
		ZoneScopedN("MaterialManager::GetMaterialSlot::ReuseFreeSlot");
		{
			ZoneScopedN("MaterialManager::GetMaterialSlot::ReuseFreeSlot::Pop");
			slot = m_freeMaterialSlots.back();
			m_freeMaterialSlots.pop_back();
		}
		// The signature belongs to the acceptance domain. Hand the reset over
		// rather than reaching into it from a worker: a recycled slot must not
		// present the previous material's row as still uploaded.
		m_slotsNeedingSignatureReset.push(slot);
	}
	else {
		ZoneScopedN("MaterialManager::GetMaterialSlot::AllocateNewSlot");
		{
			ZoneScopedN("MaterialManager::GetMaterialSlot::AllocateNewSlot::BumpCounters");
			// The capacity first: the acceptance domain reads the count, then the capacity, without the lock.
			EnsureMaterialBufferCapacity(m_materialSlotsUsed.load(std::memory_order_relaxed) + 1u);
			slot = m_materialSlotsUsed.fetch_add(1u, std::memory_order_acq_rel);
			m_materialUsageCounts.push_back(0);
		}
		m_slotsNeedingSignatureReset.push(slot);
	}
	return slot;
}

unsigned int MaterialManager::AcquirePaletteDisplacementRow(const std::vector<std::pair<uint32_t, float>>& rowScales) {
	br::render::PaletteRowScales rows = br::render::CanonicalPaletteRowScales(rowScales);
	if (rows.empty()) return 0u;
	if (rows.size() == 1u && rows.front().second <= 1.0f) return rows.front().first;
	unsigned int slot = 0;
	{
		RegistryLock registryLock(m_registryMutex);
		const auto [found, added] = m_paletteDisplacementRows.try_emplace(rows);
		++found->second.uses;
		if (!added) return found->second.slot;
		slot = found->second.slot = AllocateMaterialSlotLocked();
		m_paletteDisplacementRowKeys.emplace(slot, rows);
	}
	PostMaterialMutation([this, slot, rows = std::move(rows)]() mutable {
		if (m_programTable) m_programTable->SetPaletteDisplacementRow(slot, std::move(rows));
	});
	return slot;
}

void MaterialManager::ReleasePaletteDisplacementRow(unsigned int row) {
	{
		RegistryLock registryLock(m_registryMutex);
		// A material's own row, which its usage count keeps.
		const auto key = m_paletteDisplacementRowKeys.find(row);
		if (key == m_paletteDisplacementRowKeys.end()) return;
		const auto found = m_paletteDisplacementRows.find(key->second);
		if (--found->second.uses != 0u) return;
		m_paletteDisplacementRows.erase(found);
		m_paletteDisplacementRowKeys.erase(key);
	}
	PostMaterialMutation([this, row] {
		if (m_programTable) m_programTable->RemovePaletteDisplacementRow(row);
		ReleaseRetiredMaterialSlot(row);
	});
}

void MaterialManager::JournalMaterialRow(unsigned int materialSlot) {
	const auto valid = materialSlot < m_materialUploadSignatures.size() &&
		m_materialUploadSignatures[materialSlot].valid;
	const MaterialData base = valid ? m_materialUploadSignatures[materialSlot].materialData : MaterialData{};
	const auto count = (std::max<std::uint64_t>)(m_materialSlotsUsed.load(std::memory_order_acquire),
		static_cast<std::uint64_t>(materialSlot) + 1u);
	m_journaledMaterialRows = (std::max)(m_journaledMaterialRows, count);
	const auto capacity = (std::max<unsigned int>)(m_materialBufferCapacity, 1u);
	m_materialBaseJournal.RequestCapacity(capacity);
	m_materialCoverageJournal.RequestCapacity(capacity);
	const auto asBytes = [](const auto& value) {
		return std::span<const std::byte>(reinterpret_cast<const std::byte*>(&value), sizeof(value));
	};
	// The host row (stage 14e): what the program host, CLod's hosts and terrain read.
	const PerMaterialCB row = valid ? MakePerMaterialCB(base) : PerMaterialCB{};
	const auto revision = m_materialBaseJournal.AppendWrite(materialSlot, asBytes(row), count);
	const PerMaterialCoverageCB coverage = valid ? BuildCoverageRow(materialSlot, base) : PerMaterialCoverageCB{};
	// D173: the ray passes compile their translucency code only while some row has it (BrMaterialRayTranslucentRows).
	const bool rayTranslucent = valid && (coverage.rasterFlags & kClodRasterFlagRayTranslucent) != 0u;
	if (materialSlot >= m_slotRayTranslucent.size()) m_slotRayTranslucent.resize(static_cast<size_t>(materialSlot) + 1u, 0u);
	if ((m_slotRayTranslucent[materialSlot] != 0u) != rayTranslucent) {
		m_slotRayTranslucent[materialSlot] = rayTranslucent ? 1u : 0u;
		m_rayTranslucentRows += rayTranslucent ? 1 : -1;
		br::render::AddBrMaterialRayTranslucentRows(rayTranslucent ? 1 : -1);
	}
	const auto coverageRevision = m_materialCoverageJournal.AppendWrite(materialSlot, asBytes(coverage), count);
	assert(revision == coverageRevision);
	(void)coverageRevision;
	m_materialRowsRevision.store(revision, std::memory_order_release);
}

PerMaterialCoverageCB MaterialManager::BuildCoverageRow(unsigned int materialSlot, const MaterialData& base, bool* differs) const {
	PerMaterialCoverageCB row = BuildCoverageRowBase(materialSlot, base, differs);
	// Rays see partly through a row drawn in the transparent phases or one whose surface transmits (D166, D168): CLod leaves its
	// ray tracing instances non-opaque with both faces, and ray hits read the row's coverage as blending's opacity and what the
	// covered share lets through from the constants below (clodHostRayMaterial.hlsli ClodHostRayThrough).
	const bool blended = materialSlot < m_materialUploadSignatures.size() && m_materialUploadSignatures[materialSlot].valid &&
		m_materialUploadSignatures[materialSlot].techniqueBlend;
	const org::materials::graph::MaterialRayThrough* through =
		materialSlot < m_slotCoverage.size() && m_slotCoverage[materialSlot].rayThrough.transmits ? &m_slotCoverage[materialSlot].rayThrough : nullptr;
	if (blended || through) {
		row.rasterFlags |= kClodRasterFlagRayTranslucent;
		if (through) {
			row.rayTransmission = { static_cast<float>(through->transmission.x), static_cast<float>(through->transmission.y),
				static_cast<float>(through->transmission.z), through->straight ? 2.0f : (through->thick ? 1.0f : 0.0f) };
			row.rayAbsorption = { static_cast<float>(through->sigmaA.x), static_cast<float>(through->sigmaA.y), static_cast<float>(through->sigmaA.z),
				through->straight ? static_cast<float>(through->grazing) : 0.0f };
		}
	}
	return row;
}

PerMaterialCoverageCB MaterialManager::BuildCoverageRowBase(unsigned int materialSlot, const MaterialData& base, bool* differs) const {
	const PerMaterialCoverageCB description =
		DescriptionCoverageRow(base, materialSlot < m_materialUploadSignatures.size() ? m_materialUploadSignatures[materialSlot].descriptionCoverageUvSet : 0u,
			materialSlot < m_materialUploadSignatures.size() ? m_materialUploadSignatures[materialSlot].descriptionCoverageOpacityChannel : 0u);
	if (differs) *differs = false;
	if (materialSlot >= m_slotCoverage.size()) return description;
	if (!m_slotCoverage[materialSlot].bound) {
		// A scripted bind of a programmable coverage keeps the description's row, without its micromaps.
		PerMaterialCoverageCB row = description;
		if (m_slotCoverage[materialSlot].programmable) row.ommIdentity = 0u;
		return row;
	}
	const SlotCoverage& slot = m_slotCoverage[materialSlot];
	// A read's texture: the descriptors the material's own row names for it (the same texture by streaming id), so the row
	// publishes through the same texture binding gate; else the asset's image as a program binding resolves it.
	const auto* signature = materialSlot < m_materialUploadSignatures.size() ? &m_materialUploadSignatures[materialSlot] : nullptr;
	const auto resolve = [&](const std::shared_ptr<TextureAsset>& texture) -> std::optional<DirectX::XMUINT4> {
		if (!texture) return std::nullopt;
		const uint32_t id = IsMaterialTextureStreamingEnabledSetting() && !slot.mask ? texture->GetStreamingTextureID() : 0u;
		if (id != 0u) {
			const std::array<std::array<unsigned int, 3>, 8> named{ {
				{ base.baseColorTextureIndex, base.baseColorSamplerIndex, base.baseColorStreamingTextureID },
				{ base.opacityTextureIndex, base.opacitySamplerIndex, base.opacityStreamingTextureID },
				{ base.normalTextureIndex, base.normalSamplerIndex, base.normalStreamingTextureID },
				{ base.metallicTextureIndex, base.metallicSamplerIndex, base.metallicStreamingTextureID },
				{ base.roughnessTextureIndex, base.roughnessSamplerIndex, base.roughnessStreamingTextureID },
				{ base.emissiveTextureIndex, base.emissiveSamplerIndex, base.emissiveStreamingTextureID },
				{ base.aoMapIndex, base.aoSamplerIndex, base.aoStreamingTextureID },
				{ base.heightMapIndex, base.heightSamplerIndex, base.heightStreamingTextureID },
			} };
			for (const auto& n : named)
				if (n[2] == id) return DirectX::XMUINT4{ n[0], n[1], id, 0u };
			if (signature)
				for (const auto& binding : signature->bindings)
					if (binding.streamingTextureID == id) return DirectX::XMUINT4{ binding.descriptorIndex, binding.samplerIndex, id, 0u };
		}
		const MaterialTextureFallbacks fallbacks = TextureFallbacks();
		const auto image = texture->ImagePtr();
		if (!m_descriptorService || (!image && fallbacks.white == MaterialTextureFallbacks::kUnset)) return std::nullopt;
		return DirectX::XMUINT4{ image ? image->GetSRVInfo(0).slot.index : fallbacks.white, texture->SamplerDescriptorIndex(*m_descriptorService), id, 0u };
	};
	PerMaterialCoverageCB row = description;
	row.rasterFlags = (slot.alphaTest ? kClodRasterFlagAlphaTest : 0u) | (slot.twoSided ? kClodRasterFlagDoubleSided : 0u);
	row.factor = static_cast<float>(slot.row.factor);
	row.cutoff = static_cast<float>(slot.row.cutoff);
	// The row's D3D transform u' = t0 u + t1 v + t2, v' = t3 u + t4 v + t5, as MaterialInfo encodes one (zero is the identity).
	const std::array<double, 6>& t = slot.row.transform;
	row.uvTransformLinearDelta = { static_cast<float>(t[0] - 1.0), static_cast<float>(t[1]), static_cast<float>(t[3]), static_cast<float>(t[4] - 1.0) };
	row.uvTransformOffset = { static_cast<float>(t[2]), static_cast<float>(t[5]) };
	// The UV set the coverage samples (OP6.1): CLod decodes it for every alpha test of the row. The description's is set 0.
	row.reads = (std::min)(slot.row.uvSet, kMaterialCoverageUvSetMask) << kMaterialCoverageUvSetShift;
	row.read0 = row.read1 = {};
	for (size_t i = 0; i < slot.row.reads.size() && i < slot.textures.size(); ++i) {
		const auto read = resolve(slot.textures[i]);
		if (!read) return description; // counted at the bind (coverageUnresolved)
		AddCoverageRead(row, *read, slot.row.reads[i].channel);
	}
	row.source = slot.row.exact ? kMaterialCoverageSourceProgram : kMaterialCoverageSourceProgramProjection;
	// Rows that test nothing compute no coverage, so two untested rows agree whatever their reads.
	const bool rowTests = (row.rasterFlags & kClodRasterFlagAlphaTest) != 0u;
	const bool descriptionTests = (description.rasterFlags & kClodRasterFlagAlphaTest) != 0u;
	const bool same = rowTests == descriptionTests && (!rowTests || SameCoverage(row, description));
	// The row's opacity micromaps (OP6.2), as the preprocessor bakes them (ContentMaterialCoverage): the description's when the
	// row computes the same coverage, so the identity does not change when the program binds and does not depend on the derived
	// row's rounding; else the row's own, its UV set and transform included.
	row.ommIdentity = slot.programmable ? 0u : same ? description.ommIdentity : slot.ommIdentity;
	if (differs) *differs = !same;
	return row;
}

void MaterialManager::SetSlotCoverage(unsigned int materialSlot, SlotCoverage coverage) {
	const auto kept = [](const SlotCoverage& c) { return c.bound || c.programmable || c.rayThrough.transmits; };
	if (materialSlot >= m_slotCoverage.size()) {
		if (!kept(coverage)) return;
		m_slotCoverage.resize(static_cast<std::size_t>(materialSlot) + 1u);
	}
	if (!kept(coverage) && !kept(m_slotCoverage[materialSlot])) return;
	m_slotCoverage[materialSlot] = std::move(coverage);
	UpdateRowRasterKeys(materialSlot);
	// The coverage table publishes with the other per-slot tables: a new write of the slot's row carries the change.
	if (materialSlot < m_materialUploadSignatures.size() && m_materialUploadSignatures[materialSlot].valid) {
		JournalMaterialRow(materialSlot);
		ScheduleGpuVisibleSnapshotCommit(false);
	}
}

void MaterialManager::UpdateRowRasterKeys(unsigned int materialSlot) {
	if (!m_programTable) return;
	std::optional<uint32_t> key;
	constexpr uint32_t kKeyBits = uint32_t{ MaterialRasterFlagsAlphaTest } | uint32_t{ MaterialRasterFlagsDoubleSided };
	if (materialSlot < m_slotCoverage.size() && materialSlot < m_materialUploadSignatures.size()) {
		const SlotCoverage& coverage = m_slotCoverage[materialSlot];
		const MaterialGpuUploadSignature& signature = m_materialUploadSignatures[materialSlot];
		// The material's other raster bits (displacement) and a blended material's phases are not the program's to change.
		if (coverage.bound && coverage.keyEligible && signature.valid && !signature.techniqueBlend
			&& (signature.techniqueRasterFlags & ~kKeyBits) == 0u) {
			const uint32_t program = br::render::BrMaterialProgramKeyFlags(coverage.alphaTest, coverage.twoSided);
			if (program != (signature.techniqueRasterFlags & kKeyBits)) key = program;
		}
	}
	m_programTable->SetRowRasterKeys(materialSlot, key);
}

void MaterialManager::EnsureMaterialBufferCapacity(unsigned int requiredSlots) {
	ZoneScopedN("MaterialManager::EnsureMaterialBufferCapacity");
	ZoneValue(requiredSlots);
	const auto currentCapacity = m_materialBufferCapacity.load(std::memory_order_relaxed);
	if (requiredSlots <= currentCapacity) {
		TracyPlot("MaterialManager.MaterialBufferGrow", int64_t{ 0 });
		return;
	}
	TracyPlot("MaterialManager.MaterialBufferGrow", int64_t{ 1 });

	unsigned int newCapacity = std::max(kInitialMaterialBufferCapacity, currentCapacity);
	while (newCapacity < requiredSlots) {
		newCapacity *= 2u;
	}
	TracyPlot("MaterialManager.MaterialBufferOldCapacity", static_cast<int64_t>(currentCapacity));
	TracyPlot("MaterialManager.MaterialBufferNewCapacity", static_cast<int64_t>(newCapacity));

	m_materialBufferCapacity.store(newCapacity, std::memory_order_release);
}

void MaterialManager::EnsureBinBufferCapacity(unsigned int requiredSlots) {
	ZoneScopedN("MaterialManager::EnsureBinBufferCapacity");
	ZoneValue(requiredSlots);
	const auto module = std::atomic_load(&m_materialsModule);
	const auto currentCapacity = module ? module->BinCapacity() : 0u;
	if (!module || requiredSlots <= currentCapacity) {
		TracyPlot("MaterialManager.BinBufferGrow", int64_t{ 0 });
		return;
	}
	TracyPlot("MaterialManager.BinBufferGrow", int64_t{ 1 });
	// A new version of every classification buffer, in one group post (nothing is copied: the GPU rewrites them each frame). The
	// material states from here on require the root that names them.
	const auto newCapacity = module->EnsureBinCapacity(requiredSlots);
	if (const auto publication = br::render::GetModulePublicationService()) m_binCapacityRoot.store(publication->PostedRootRevision());
	TracyPlot("MaterialManager.BinBufferOldCapacity", static_cast<int64_t>(currentCapacity));
	TracyPlot("MaterialManager.BinBufferNewCapacity", static_cast<int64_t>(newCapacity));
	spdlog::info("MaterialManager: growing the classification buffers oldCapacity={} newCapacity={} requiredSlots={}",
		currentCapacity,
		newCapacity,
		requiredSlots);
	if (m_programTable) m_programTable->EnsureBinCapacity(newCapacity);
}

void MaterialManager::SetMaterialsModule(std::shared_ptr<::org::materials::Module> module) {
	if (module) {
		// The program table: its storage is the module's, and its own families post through the renderer's module publication
		// service (made before this manager). Set once, before any material is bound (the renderer sets the module at startup).
		if (!m_programTable) {
			m_programTable = std::make_unique<br::render::BrMaterialProgramTable>(br::render::GetModulePublicationService(), module);
			m_programTable->AddResources(m_resources, m_resolvers);
			// Texture streaming is the programs' footprint feedback's client (Materials_Cutover.md stage 3e).
			m_programTable->SetFootprintSink([streaming = m_textureStreamingManager.get()](std::span<const std::pair<uint32_t, float>> footprints) {
				if (streaming) streaming->ReportTextureFootprints(footprints);
			});
		}
		if (const auto publication = br::render::GetModulePublicationService()) m_binCapacityRoot.store(publication->PostedRootRevision());
		if (m_programTable) {
			m_programTable->SetPixelCountResolver(module->BinResolver(0, ::org::materials::BinBuffer::PixelCounts));
			m_programTable->SetHitCountResolver(module->BinResolver(1, ::org::materials::BinBuffer::PixelCounts)); // the hit classification's
			m_programTable->EnsureBinCapacity(module->BinCapacity());
		}
	}
	const bool set = module != nullptr;
	std::atomic_store(&m_materialsModule, std::move(module));
	// The first material state (none is committed without the module).
	if (set) ScheduleGpuVisibleSnapshotCommit(true);
}

bool MaterialManager::TryGetBin(br::render::MaterialBinKey key, unsigned int& slot) const {
	RegistryLock registryLock(m_registryMutex);
	return m_binRegistry.TryGet(key, slot);
}

bool MaterialManager::RequestExternalMaterialTextureReadback(
	const std::shared_ptr<org::PixelBuffer>& image,
	std::wstring outputFile,
	std::function<void()> callback)
{
	return m_textureStreamingManager &&
		m_textureStreamingManager->RequestExternalMaterialTextureReadback(
			image, std::move(outputFile), std::move(callback));
}

std::uint64_t MaterialManager::CommitGpuVisibleSnapshot(bool forceGraphSnapshot) {
	const auto commitStarted = std::chrono::steady_clock::now();
	struct CommitDurationRecorder {
		std::chrono::steady_clock::time_point started;
		~CommitDurationRecorder() {
			basic_telemetry::Record("SARP.Material.SnapshotCommitDurationNs",
				static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
					std::chrono::steady_clock::now() - started).count()));
		}
	} durationRecorder{ commitStarted };
	basic_telemetry::AddCounter("SARP.Material.SnapshotCommitAttempts");
	m_snapshotCommitAttempts.fetch_add(1, std::memory_order_relaxed);
	if (forceGraphSnapshot) basic_telemetry::AddCounter("SARP.Material.SnapshotCommitForcedAttempts");
	// Scheduled onto TaskDomain::MaterialAcceptance, so it owns the journals and
	// signatures outright; only the compile-flag and raster-bucket reads below
	// belong to the registry.
	MaterialAcceptanceScope acceptance;
	DrainPostedMaterialMutations();
	BT_ZONE_SCOPE("MaterialManager::CommitGpuVisibleSnapshot");
	// No state before the materials module: no buffer would hold its bins. SetMaterialsModule commits once it is set.
	if (!std::atomic_load(&m_materialsModule)) return 0;
	if (m_programTable) {
		// Program bins: acquired here, before the slots are counted; live once the published state lists them.
		std::shared_ptr<const br::render::PublishedRendererState> published;
		if (const auto source = br::render::PublishedStateSource::ProcessSource()) published = source->Load();
		const auto materialState = published ? published->materials.payload.Get<br::render::PublishedMaterialState>() : nullptr;
		m_programTable->Commit(
			[this](br::render::MaterialBinKey key) { return AcquireBin(key); },
			[this](br::render::MaterialBinKey key) {
				// The bin's last use, then its slot back to the registry for the next program bin.
				RegistryLock registryLock(m_registryMutex);
				if (!m_binRegistry.Release(key, 1u) || !m_binRegistry.Reclaim(key)) {
					spdlog::error("Material programs: bin 0x{:X} could not be reclaimed", key);
				}
			},
			[materialState](br::render::MaterialBinKey key) {
				std::uint32_t slot = 0;
				return materialState != nullptr && materialState->TryGetBin(key, slot);
			},
			// Blended programs' forward buckets (Materials_Cutover.md stage 6).
			br::render::BrMaterialProgramTable::RasterBuckets{
				.acquireBucket = [this](uint32_t flags) { return AcquireRasterBucket(static_cast<MaterialRasterFlags>(flags)); },
				.releaseBucket = [this](uint32_t flags) { ReleaseRasterBucket(static_cast<MaterialRasterFlags>(flags)); },
				.publishedBuckets = materialState != nullptr
					? std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(materialState->rasterBucketFlags.data()),
						materialState->rasterBucketFlags.size())
					: std::span<const uint32_t>{},
			});
		LogContentProgramStats(false);
		if (auto shapes = m_programTable->TakeShapeChanges()) PublishMaterialShapes(std::move(*shapes));
		if (const auto bounds = m_programTable->TakeDisplacementBounds()) {
			std::lock_guard observerLock(m_displacementBoundsObserverMutex);
			if (m_displacementBoundsObserver) m_displacementBoundsObserver(*bounds);
		}
	}
	unsigned int binsUsed = 0;
	{
		RegistryLock registryLock(m_registryMutex);
		binsUsed = m_binRegistry.GetSlotsUsed();
	}
	const auto materialsModule = std::atomic_load(&m_materialsModule);
	if (materialsModule && binsUsed > materialsModule->BinCapacity()) {
		BT_ZONE_SCOPE("MaterialManager::CommitGpuVisibleSnapshot::EnsureBinBufferCapacity");
		EnsureBinBufferCapacity(binsUsed);
	}
	// Bins past the classification buffers' posted capacity are not published (none before the module is set).
	const auto publishedSlots = (std::min<unsigned int>)(binsUsed, materialsModule ? materialsModule->BinCapacity() : 0u);

	std::vector<br::render::MaterialBinEntryDTO> activeBinKeys;
	std::vector<MaterialRasterFlags> rasterBucketFlags;
	{
		BT_ZONE_SCOPE("MaterialManager::CommitGpuVisibleSnapshot::PublishActiveFlags");
		// Registry state: import workers acquire raster buckets concurrently with this
		// publication.
		RegistryLock registryLock(m_registryMutex);
		const auto& registryActiveFlags = m_binRegistry.GetActiveKeys();
		const auto& registryActiveSlots = m_binRegistry.GetActiveSlots();
		::std::vector<br::render::MaterialBinEntryDTO> captured;
		captured.reserve(registryActiveFlags.size());
		// A slot beyond publishedSlots is dropped below: material evaluation then never dispatches that bin, so geometry that
		// rasterized correctly is never shaded.
		if (publishedSlots < binsUsed) {
			static std::atomic<std::uint32_t> loggedBinClamps{ 0 };
			if (loggedBinClamps.fetch_add(1, std::memory_order_relaxed) < 32u) {
				spdlog::warn(
					"MaterialManager: material bin table clamped; slotsUsed={} published={} dropped={} binCapacity={}",
					binsUsed, publishedSlots,
					binsUsed - publishedSlots,
					materialsModule ? materialsModule->BinCapacity() : 0u);
			}
		}
		const auto activeCount = (std::min)(registryActiveFlags.size(), registryActiveSlots.size());
		for (std::size_t i = 0; i < activeCount; ++i) {
			const auto slot = registryActiveSlots[i];
			if (slot >= publishedSlots) {
				continue;
			}
			captured.push_back({ registryActiveFlags[i], slot });
		}
		activeBinKeys = std::move(captured);
	}
	{
		BT_ZONE_SCOPE("MaterialManager::CommitGpuVisibleSnapshot::PublishRasterBuckets");
		RegistryLock registryLock(m_registryMutex);
		rasterBucketFlags.reserve(m_rasterBucketsUsed);
		for (unsigned int bucket = 0; bucket < m_rasterBucketsUsed; ++bucket) {
			rasterBucketFlags.push_back(bucket < m_bucketToRasterFlagMapping.size()
				? m_bucketToRasterFlagMapping[bucket]
				: MaterialRasterFlags::MaterialRasterFlagsNone);
		}
	}

	if constexpr (kEnableMaterialStateGraph) if (const auto source = br::render::PublishedStateSource::ProcessSource()) {
		if (const auto published = source->Load()) {
			if (const auto materialState = published->materials.payload.Get<br::render::PublishedMaterialState>()) {
				const auto revision = published->materials.revision;
				// Acknowledgement advances several journals and buffer-family retirement
				// cursors. Replaying it every render update was both unnecessary and a
				// sizeable host-thread cost while a material revision remained current.
				if (revision > m_acknowledgedMaterialPublishedRevision && m_materialBufferFamilies[0]) {
					m_materialBaseJournal.Acknowledge(materialState->baseTable);
					m_materialCoverageJournal.Acknowledge(materialState->coverageTable);
					m_materialBufferFamilies[0]->Acknowledge(materialState->baseTable);
					m_materialBufferFamilies[1]->Acknowledge(materialState->coverageTable);
					m_acknowledgedMaterialPublishedRevision = revision;
					if (revision >= m_materialStateRevision) m_materialStateRetry.Succeeded();
				}
			}
		}
	}
	if constexpr (kEnableMaterialStateGraph) if (m_rendererStateRequests) {
		// The per-slot tables and their MaterialTable root are one mutable
		// publication epoch. Keep newer row mutations in the authoritative journals
		// until the previously admitted root is render-visible and acknowledged.
		// Admitting another root earlier retains another exact four-backing closure;
		// under streaming churn that exhausts the bounded rings and strands the
		// render-visible table at an early (often startup-only) row extent.
		if (m_materialStateRevision > m_acknowledgedMaterialPublishedRevision) {
			// A root that failed is never acknowledged: after a wait, the tables as they are now are posted again.
			if (!m_materialStateRetry.Due(*m_rendererStateRequests, m_materialStateHandle.version,
				m_acknowledgedMaterialPublishedRevision, "Material table")) {
				basic_telemetry::AddCounter("SARP.Material.GraphSnapshotMailboxCoalesced");
				return 0;
			}
			// The root may have failed because a table's version did, and the handles kept for unchanged rows name that version.
			bool tableFailed = false;
			for (const auto& family : m_materialBufferFamilies) tableFailed |= family->RetireFailed(*m_rendererStateRequests);
			if (tableFailed) {
				m_materialTableHandles = {};
				m_materialTableHandleRowsRevision = 0;
			}
			m_materialStateFingerprint = 0;
			m_materialStateDirtyFrames = 4;
		}
		std::uint64_t fingerprint = publishedSlots;
		const auto mix = [&fingerprint](std::uint64_t value) {
			fingerprint ^= value + 0x9e3779b97f4a7c15ull + (fingerprint << 6u) + (fingerprint >> 2u);
		};
		for (const auto& entry : activeBinKeys) {
			mix(entry.key);
			mix(entry.slot);
		}
		for (const auto flags : rasterBucketFlags) mix(static_cast<std::uint64_t>(flags));
		mix(m_materialRowsRevision.load(std::memory_order_acquire));
		if (fingerprint != m_pendingMaterialStateFingerprint) {
			m_pendingMaterialStateFingerprint = fingerprint;
			m_materialStateStableFrames = 0;
		} else if (m_materialStateStableFrames < 4u) {
			++m_materialStateStableFrames;
		}
		if (fingerprint != m_materialStateFingerprint) {
			++m_materialStateDirtyFrames;
		} else {
			m_materialStateDirtyFrames = 0;
		}
		// Prefer a short quiet window during bulk creation, but cap the debounce.
		// Texture adoption can change at least one row every frame for a long time;
		// waiting for global quiescence would leave the active table pointing at
		// descriptors displaced by newer texture bindings indefinitely.
		if (fingerprint != m_materialStateFingerprint &&
			(forceGraphSnapshot || m_materialStateStableFrames >= 4u ||
				m_materialStateDirtyFrames >= 4u)) {
			basic_telemetry::AddCounter("SARP.Material.GraphSnapshotAttempts");
			m_materialStateFingerprint = fingerprint;
			m_materialStateDirtyFrames = 0;
			if (!m_uploadService) {
				spdlog::error("Material graph publication skipped: upload service unavailable");
				return m_materialStateRevision;
			}
			auto baseCapture = m_materialBaseJournal.CaptureDesired();
			auto coverageCapture = m_materialCoverageJournal.CaptureDesired();
			const auto rowsRevision = baseCapture.writeSequence;
			// The tables form one material version. Worker admission may
			// append a row between these individually locked captures; defer that
			// sample instead of submitting different bytes under one revision. Slot
			// allocation can also run ahead of immutable row completion; requesting a
			// root for that partial extent creates a permanently obsolete retrying
			// version that prevents its successor from owning the address.
			// Slot allocation runs on admission workers under the registry lock, so
			// read the row extent once. The root validates its exact table versions
			// against this count; re-reading it after the captures could name a slot
			// allocated in between, and that root would retry forever.
			const auto materialRowCount = [&] {
				RegistryLock registryLock(m_registryMutex);
				return m_materialSlotsUsed.load(std::memory_order_acquire);
			}();
			if (rowsRevision == 0 || coverageCapture.writeSequence != rowsRevision ||
				m_materialRowsRevision.load(std::memory_order_acquire) != rowsRevision ||
				baseCapture.elementCount != materialRowCount ||
				coverageCapture.elementCount != materialRowCount) {
				m_materialStateFingerprint = 0;
				m_materialStateDirtyFrames = 4;
				basic_telemetry::AddCounter("SARP.Material.GraphCaptureRaceDeferred");
				// A race clears within a frame or two. One that lasts keeps the table root unpublished, and every frame waits on
				// it (the renderer's "frame waits for publications"): say which side disagrees.
				const auto now = std::chrono::steady_clock::now();
				if (m_materialCaptureDeferredSince == std::chrono::steady_clock::time_point{}) m_materialCaptureDeferredSince = now;
				if (now - m_materialCaptureDeferredSince > std::chrono::seconds(1) && now - m_materialCaptureDeferredLogged > std::chrono::seconds(2)) {
					m_materialCaptureDeferredLogged = now;
					spdlog::warn("Material table capture deferred for {} ms: rows revision {} (coverage {}, last row write {}), "
						"row counts base {} coverage {}, slots used {}",
						std::chrono::duration_cast<std::chrono::milliseconds>(now - m_materialCaptureDeferredSince).count(), rowsRevision,
						coverageCapture.writeSequence, m_materialRowsRevision.load(std::memory_order_acquire), baseCapture.elementCount,
						coverageCapture.elementCount, materialRowCount);
				}
				return m_materialStateRevision;
			}
			m_materialCaptureDeferredSince = {};
			std::array<br::render::ArtifactRequestResult, 2> tableRequests{};
			const bool reuseTableHandles = m_materialTableHandleRowsRevision == rowsRevision &&
				std::ranges::all_of(m_materialTableHandles, [](const auto& handle) {
					return static_cast<bool>(handle);
				});
			if (reuseTableHandles) {
				for (std::size_t index = 0; index < tableRequests.size(); ++index) {
					tableRequests[index].status = br::render::ArtifactRequestStatus::AlreadyDesired;
					tableRequests[index].version = m_materialTableHandles[index].version;
					tableRequests[index].lease = m_materialTableHandles[index].lease;
				}
				basic_telemetry::AddCounter("SARP.Material.GraphTableVersionsReused", tableRequests.size());
			} else {
				tableRequests[0] = m_materialBufferFamilies[0]->RequestCapture(
					*m_rendererStateRequests, m_uploadService, rowsRevision,
					std::move(baseCapture));
				tableRequests[1] = m_materialBufferFamilies[1]->RequestCapture(
					*m_rendererStateRequests, m_uploadService, rowsRevision,
					std::move(coverageCapture));
			}
			const auto& baseRequest = tableRequests[0];
			const auto& coverageRequest = tableRequests[1];
			if (!baseRequest || !coverageRequest) {
				spdlog::error(
					"Material graph table request rejected: rows={} base={} coverage={}",
					rowsRevision,
					static_cast<unsigned>(baseRequest.status),
					static_cast<unsigned>(coverageRequest.status));
				m_materialStateFingerprint = 0;
				m_materialStateDirtyFrames = 4;
				return m_materialStateRevision;
			}
			if (!reuseTableHandles) {
				m_materialTableHandleRowsRevision = rowsRevision;
				for (std::size_t index = 0; index < tableRequests.size(); ++index)
					m_materialTableHandles[index] = tableRequests[index].Handle();
			}
			auto input = std::make_shared<br::render::MaterialStateBuildInput>();
			input->sourceFingerprint = fingerprint;
			input->materialRowsRevision = rowsRevision;
			input->materialRowCount = materialRowCount;
			// Texture mip residency is owned by TextureStreamingManager. The descriptor
			// indices captured in the material rows already name usable coarse-mip
			// bindings and remain stable while streaming upgrades their contents. Do not
			// make table publication wait for every texture's asynchronous graph state.
			input->slotsUsed = publishedSlots;
			input->activeBinKeys = activeBinKeys;
			input->rasterBucketFlags = rasterBucketFlags;
			input->baseTableKey = m_materialBufferFamilies[0]->Configuration().address;
			input->coverageTableKey = m_materialBufferFamilies[1]->Configuration().address;
			const auto revision = ++m_materialStateRevision;
			std::vector<br::render::ArtifactRequirement> requirements{
				br::render::Exact(baseRequest.version, br::render::ArtifactReadiness::UploadSubmitted),
				br::render::Exact(coverageRequest.version, br::render::ArtifactReadiness::UploadSubmitted)
			};
			// The module publication root that posted the classification buffers holding these bins: a frame binding this state
			// binds that root or a later one, so its buffers hold every bin it lists.
			if (const auto binRoot = m_binCapacityRoot.load(); binRoot != 0)
				requirements.push_back(br::render::LatestAtLeast({ br::render::ArtifactKind::ModulePublication, 0, 0 }, binRoot,
					br::render::ArtifactReadiness::CpuReady));
			const auto materialRequest = m_rendererStateRequests->SubmitLatest({
				{ br::render::ArtifactKind::MaterialTable, 0, 0 }, revision, requirements,
				br::render::ArtifactPayload::Make<br::render::MaterialStateBuildInput>(std::move(input)),
				fingerprint == 0 ? 1u : fingerprint });
			if (materialRequest) {
				m_materialStateHandle = materialRequest.Handle();
				basic_telemetry::AddCounter("SARP.Material.GraphSnapshotRequests");
				basic_telemetry::Record("SARP.Material.RowsAppliedPerGraphSnapshot",
					m_materialRowsAppliedSinceGraphSnapshot);
				m_materialRowsAppliedSinceGraphSnapshot = 0;
			} else {
				// Admission did not consume this desired state. Reopen the
				// latest-wins mailbox; otherwise the committed fingerprint makes
				// every later frame believe this unpublished snapshot is current,
				// and its revision, never published, keeps the gate above closed.
				--m_materialStateRevision;
				m_materialStateFingerprint = 0;
				m_materialStateDirtyFrames = 4;
				basic_telemetry::AddCounter("SARP.Material.GraphSnapshotAdmissionRejected");
				static std::atomic<std::uint32_t> loggedRejections{ 0 };
				if (loggedRejections.fetch_add(1, std::memory_order_relaxed) < 8u)
					spdlog::warn("Material table root rejected at admission: revision {} status {}", revision, static_cast<unsigned>(materialRequest.status));
			}
		}
	}
	return m_materialStateRevision != 0 &&
		m_materialStateFingerprint == m_pendingMaterialStateFingerprint
		? m_materialStateRevision : 0;
}

void MaterialManager::NoteRowRefused(const br::render::MaterialRowArtifact& row, const char* reason) {
	if (m_rowsRefused.fetch_add(1, std::memory_order_relaxed) < 16u)
		spdlog::warn("Material row refused ({}): material {} slot {} source revision {}", reason, row.materialID, row.materialSlot, row.sourceRevision);
}

std::string MaterialManager::DescribeSnapshotCommit() const {
	auto text = std::format("commit attempts {} scheduled {} desired revision {} acknowledged {}; rows requested {} applied {} refused {} superseded {}",
		m_snapshotCommitAttempts.load(std::memory_order_relaxed), m_snapshotCommitScheduled.load(std::memory_order_acquire), m_materialStateRevision,
		m_acknowledgedMaterialPublishedRevision, m_rowRequestsAccepted.load(std::memory_order_relaxed), m_rowsApplied.load(std::memory_order_relaxed),
		m_rowsRefused.load(std::memory_order_relaxed), m_rowsSuperseded.load(std::memory_order_relaxed));
	if (const auto material = m_lastRequestedRowMaterial.load(std::memory_order_relaxed); material && m_rendererStateRequests) {
		const auto row = m_rendererStateRequests->Diagnose({ br::render::ArtifactKind::Material, material, 0 });
		text += std::format("; last row material {}: desired {} revision {} readiness {} blockers {} error '{}' chain '{}'", material,
			row.desiredRevision, row.artifact.revision, static_cast<unsigned>(row.artifact.readiness), row.blockers.size(), row.error,
			row.blockerChain);
		for (const auto& blocker : row.blockers) {
			const auto current = m_rendererStateRequests->Diagnose(blocker.key);
			text += std::format("; blocker kind {} id {} needs {} has {} readiness {} desired {} chain '{}'", static_cast<unsigned>(blocker.key.kind),
				blocker.key.primaryID, blocker.minimumRevision, current.artifact.revision, static_cast<unsigned>(current.artifact.readiness),
				current.desiredRevision, current.blockerChain);
			if (blocker.key.kind == br::render::ArtifactKind::TextureBinding && current.desiredRevision == 0) {
				// No binding asked for yet: the texture's residency has not finished.
				if (m_textureStreamingManager)
					text += " (" + m_textureStreamingManager->DescribePipelineTexture(static_cast<std::uint32_t>(blocker.key.primaryID)) + ")";
			}
		}
	}
	return text;
}

void MaterialManager::ScheduleGpuVisibleSnapshotCommit(bool forceGraphSnapshot) {
	if (forceGraphSnapshot) m_forceSnapshotCommit.store(true, std::memory_order_release);
	bool expected = false;
	if (!m_snapshotCommitScheduled.compare_exchange_strong(
		expected, true, std::memory_order_acq_rel)) return;
	const bool submitted = m_snapshotCommitScope.Valid() &&
		TaskSchedulerManager::GetInstance().Submit(
			m_snapshotCommitScope, TaskLane::Streaming, TaskDomain::MaterialAcceptance,
			"MaterialManager::CommitGpuVisibleSnapshot",
			[this](const br::TaskContext& context) {
				if (!context.StopRequested()) {
					const bool force = m_forceSnapshotCommit.exchange(
						false, std::memory_order_acq_rel);
					(void)CommitGpuVisibleSnapshot(force);
				}
				m_snapshotCommitScheduled.store(false, std::memory_order_release);
				// Close the producer race: a force request arriving after the exchange
				// above must schedule a successor even if it observed this task active.
				if (!context.StopRequested() &&
					m_forceSnapshotCommit.load(std::memory_order_acquire)) {
					ScheduleGpuVisibleSnapshotCommit(true);
				}
			});
	if (!submitted) m_snapshotCommitScheduled.store(false, std::memory_order_release);
}

bool MaterialManager::TryActivatePublishedMaterialState(
	const std::shared_ptr<const br::render::PublishedRendererState>& published) {
	const auto materialState = published
		? published->materials.payload.Get<br::render::PublishedMaterialState>() : nullptr;
	if (!materialState || !materialState->baseTable ||
		!materialState->coverageTable || published->materials.revision == 0 ||
		published->materials.revision < m_activeMaterialPublishedRevision) {
		return false;
	}
	// A published material state is immutable and closed over the exact texture
	// binding and upload revisions used to build it.  Do not require it to equal
	// the newest desired revision here: texture streaming can invalidate the next
	// revision every frame, and that latest-only gate prevented every completed
	// intermediate state from ever becoming active.  Activate coherent revisions
	// monotonically while the graph continues preparing the newest state.
	for (const auto& resolver : m_materialTableResolvers) {
		if (!resolver) {
			return false;
		}
	}
	if (published->materials.revision == m_activeMaterialPublishedRevision) {
		return true;
	}
	m_materialGraphActive = true;
	m_activeMaterialPublishedRevision = published->materials.revision;
	return true;
}

unsigned int MaterialManager::AcquireBin(br::render::MaterialBinKey key, unsigned int count) {
	ZoneScopedN("MaterialManager::AcquireBin");
	if (count == 0u) {
		throw std::invalid_argument("AcquireBin requires a non-zero count");
	}
	RegistryLock registryLock(m_registryMutex);
	const auto result = m_binRegistry.Acquire(key, count);
	// This is an authoring mutation only. GPU scratch capacity is reconciled by
	// CommitGpuVisibleSnapshot, which publishes the matching material revision;
	// resizing a live scratch buffer from an import worker races frame recording.
	return result.slot;
}

bool MaterialManager::ReleaseBin(br::render::MaterialBinKey key, unsigned int count) {
	ZoneScopedN("MaterialManager::ReleaseBin");
	RegistryLock registryLock(m_registryMutex);
	if (!m_binRegistry.Release(key, count)) {
		spdlog::error(
			"MaterialManager::ReleaseBin rejected key=0x{:X} count={}",
			key,
			count);
		return false;
	}
	return true;
}

unsigned int MaterialManager::GetRasterBucketCount() const {
	RegistryLock registryLock(m_registryMutex);
	return m_rasterBucketsUsed;
}

unsigned int MaterialManager::GetRasterBucketForFlags(MaterialRasterFlags rasterFlags) const {
	RegistryLock registryLock(m_registryMutex);
	return GetRasterBucketForFlagsLocked(rasterFlags);
}

unsigned int MaterialManager::GetRasterBucketForFlagsLocked(MaterialRasterFlags rasterFlags) const {
	const auto it = m_rasterFlagToBucketMapping.find(static_cast<uint32_t>(rasterFlags));
	if (it != m_rasterFlagToBucketMapping.end()) {
		return it->second;
	}
	spdlog::error("Raster flags not found in mapping!");
	return 0;
}

MaterialRasterFlags MaterialManager::GetRasterFlagsForBucket(unsigned int bucketIndex) const {
	RegistryLock registryLock(m_registryMutex);
	if (bucketIndex < m_bucketToRasterFlagMapping.size()) {
		return m_bucketToRasterFlagMapping[bucketIndex];
	}
	spdlog::error("Bucket index out of range!");
	return MaterialRasterFlags::MaterialRasterFlagsNone;
}

unsigned int MaterialManager::AcquireRasterBucket(MaterialRasterFlags rasterFlags, unsigned int count) {
	if (count == 0u) {
		// A lookup is still a read of registry state: another thread may be
		// inserting a bucket, and rehashing the map underneath this find is a
		// crash rather than a stale answer.
		RegistryLock registryLock(m_registryMutex);
		return GetRasterBucketForFlagsLocked(rasterFlags);
	}
	RegistryLock registryLock(m_registryMutex);

	unsigned int slot;
	auto it = m_rasterFlagToBucketMapping.find(static_cast<uint32_t>(rasterFlags));
	if (it != m_rasterFlagToBucketMapping.end()) {
		slot = it->second;
		m_rasterBucketUsageCounts[slot] += count;
		return slot;
	}
	if (!m_freeRasterBuckets.empty()) {
		slot = m_freeRasterBuckets.back();
		m_freeRasterBuckets.pop_back();
		m_bucketToRasterFlagMapping[slot] = rasterFlags;
		m_rasterBucketUsageCounts[slot] = count;
	}
	else {
		slot = m_rasterBucketsUsed++;
		m_bucketToRasterFlagMapping.push_back(rasterFlags);
		m_rasterBucketUsageCounts.push_back(count);
	}

	m_rasterFlagToBucketMapping[static_cast<uint32_t>(rasterFlags)] = slot;
	return slot;
}

void MaterialManager::ReleaseRasterBucket(MaterialRasterFlags rasterFlags) {
	RegistryLock registryLock(m_registryMutex);
	const auto it = m_rasterFlagToBucketMapping.find(static_cast<uint32_t>(rasterFlags));
	if (it == m_rasterFlagToBucketMapping.end()) {
		spdlog::error("Raster flags not found in mapping during release!");
		return;
	}

	const unsigned int slot = it->second;
	if (slot >= m_rasterBucketUsageCounts.size() || m_rasterBucketUsageCounts[slot] == 0u) {
		spdlog::error("Raster bucket usage underflow for slot {}!", slot);
		return;
	}

	m_rasterBucketUsageCounts[slot]--;
	if (m_rasterBucketUsageCounts[slot] != 0u) {
		return;
	}

	m_rasterFlagToBucketMapping.erase(it);
	m_bucketToRasterFlagMapping[slot] = MaterialRasterFlagsNone;
	m_freeRasterBuckets.push_back(slot);

	while (m_rasterBucketsUsed > 0u) {
		const unsigned int tailSlot = m_rasterBucketsUsed - 1u;
		if (tailSlot >= m_rasterBucketUsageCounts.size() ||
			m_rasterBucketUsageCounts[tailSlot] != 0u ||
			m_bucketToRasterFlagMapping[tailSlot] != MaterialRasterFlagsNone) {
			break;
		}

		m_rasterBucketsUsed--;
		m_bucketToRasterFlagMapping.pop_back();
		m_rasterBucketUsageCounts.pop_back();
		m_freeRasterBuckets.erase(
			std::remove(m_freeRasterBuckets.begin(), m_freeRasterBuckets.end(), tailSlot),
			m_freeRasterBuckets.end());
	}
}
