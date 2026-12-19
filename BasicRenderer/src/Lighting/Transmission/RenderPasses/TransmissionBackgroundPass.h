#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "BuiltinResources.h"
#include "Render/PassBuilders.h"
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include "Resources/PixelBuffer.h"
#include "Runtime/Settings/SettingsManager.h"
#include "Pipeline/PipelineState/PipelineDescs.h"
#include <BasicRenderer/Pipeline/PipelineDesc.h>
#include "Pipeline/PassSupport/RecordHelpers.h"
#include "BasicRenderer/Extensions/RenderContext.h"
#include "../shaders/PerPassRootConstants/transmissionBackgroundRootConstants.h"

// The transmission background (Materials_Cutover.md D160; Materials_Overhaul_Plan.md §11.7, "As built, OP10.9"): what raster's
// forward bucket sees through a thick specular transmission. After deferred shading and the subsurface passes, before the transparent
// tail (BrTransparentTailInsertPoint), Builtin::Color::TransmissionBackground takes the opaque HDR image and its linear depth (mip 0,
// rgb and a) and a mip chain of box averages; CLod's AVBOIT shade reads it through the shade interface (BrCLodBindings.cpp) and
// samples it at the refracted point, the mip from the roughness and the IOR (clodHostShade.hlsli ClodHostRefractedBackground).
// Three passes: the copy (stage 0), mips 1-5 from mip 0 (stage 1), mips 6-10 from mip 5 (stage 2). Built only with CLod's transparent
// geometry (ClusterLodAlphaTechnique), whose passes are the only readers.
inline constexpr const char* kTransmissionBackgroundPassNames[3] = {
	"TransmissionBackgroundCopyPass", "TransmissionBackgroundDownsamplePass1", "TransmissionBackgroundDownsamplePass2" };

struct TransmissionBackgroundFrame {
	uint32_t width = 0u;
	uint32_t height = 0u;
	bool operator==(const TransmissionBackgroundFrame&) const = default;
};

struct TransmissionBackgroundBindings {
	br::PipelineState pipeline;
	org::DeclaredViewToken source;
	std::array<org::DeclaredViewToken, 5> targets{};
	uint32_t targetCount = 0u;
	uint32_t sourceMip = 0u;
	bool copy = false;
};

class TransmissionBackgroundPass
	: public org::TypedRenderGraphPass<TransmissionBackgroundPass, TransmissionBackgroundFrame, TransmissionBackgroundBindings> {
public:
	TransmissionBackgroundPass(uint32_t stage, uint32_t mipCount) : m_stage(stage), m_mipCount(mipCount) {}

	TransmissionBackgroundBindings Declare(org::PassBuilder& builder) {
		TransmissionBackgroundBindings bindings{};
		builder.ConstantBuffer(Builtin::PerFrameBuffer);
		if (m_stage == 0u) {
			builder.ShaderResource(Builtin::Color::HDRColorTarget);
			builder.ShaderResource(Subresources(Builtin::PrimaryCamera::LinearDepthMap, org::Mip{ 0, 1 }));
			bindings.targets[0] = builder.UnorderedAccess(Subresources(Builtin::Color::TransmissionBackground, org::Mip{ 0, 1 }),
				org::UavView{ UINT32_MAX, 0u }).View();
			bindings.targetCount = 1u;
			bindings.copy = true;
			bindings.pipeline = br::render::DeclarePipeline(br::render::ComputePipeline(L"Shaders/Lighting/transmissionBackground.hlsl",
				L"TransmissionBackgroundCopyCS", "Lighting.TransmissionBackground.Copy.PSO"));
			return bindings;
		}
		bindings.sourceMip = m_stage == 1u ? 0u : 5u;
		bindings.targetCount = std::min(5u, m_mipCount - std::min(m_mipCount, bindings.sourceMip + 1u));
		bindings.source = builder.ShaderResource(Subresources(Builtin::Color::TransmissionBackground, org::Mip{ bindings.sourceMip, 1 }),
			org::SrvView{ UINT32_MAX, bindings.sourceMip }).View();
		if (bindings.targetCount > 0u) {
			std::vector<org::UavView> views;
			for (uint32_t i = 0; i < bindings.targetCount; ++i) views.push_back(org::UavView{ UINT32_MAX, bindings.sourceMip + 1u + i });
			const auto use = builder.UnorderedAccess(
				Subresources(Builtin::Color::TransmissionBackground, org::Mip{ bindings.sourceMip + 1u, bindings.targetCount }),
				std::span<const org::UavView>(views));
			for (uint32_t i = 0; i < bindings.targetCount; ++i) bindings.targets[i] = use.View(i);
		}
		bindings.pipeline = br::render::DeclarePipeline(br::render::ComputePipeline(L"Shaders/Lighting/transmissionBackground.hlsl",
			L"TransmissionBackgroundDownsampleCS", "Lighting.TransmissionBackground.Downsample.PSO"));
		return bindings;
	}

	TransmissionBackgroundFrame Prepare(const TransmissionBackgroundBindings&, const org::PassPrepareContext& preparation) const {
		TransmissionBackgroundFrame frame{};
		if (const auto* update = preparation.preparationData->Get<UpdateContext>()) {
			frame.width = update->renderResolution.x;
			frame.height = update->renderResolution.y;
		}
		return frame;
	}

	static void Record(const TransmissionBackgroundBindings& bindings, const TransmissionBackgroundFrame& frame, org::PassRecordContext& recording) {
		if (bindings.targetCount == 0u || frame.width == 0u || frame.height == 0u) return;
		const uint32_t width = std::max(frame.width >> bindings.sourceMip, 1u);
		const uint32_t height = std::max(frame.height >> bindings.sourceMip, 1u);
		br::render::MiscConstants constants{};
		constants[TRANSMISSION_BACKGROUND_SOURCE_SIZE] = std::min(width, 0xffffu) | (std::min(height, 0xffffu) << 16u);
		constexpr uint32_t slots[5] = { TRANSMISSION_BACKGROUND_TARGET0_UAV, TRANSMISSION_BACKGROUND_TARGET1_UAV, TRANSMISSION_BACKGROUND_TARGET2_UAV,
			TRANSMISSION_BACKGROUND_TARGET3_UAV, TRANSMISSION_BACKGROUND_TARGET4_UAV };
		for (uint32_t i = 0; i < 5u; ++i) constants[slots[i]] = i < bindings.targetCount ? recording.Index(bindings.targets[i]) : ~0u;
		if (bindings.copy) {
			br::render::DispatchCompute(recording, bindings.pipeline, constants, (width + 7u) / 8u, (height + 7u) / 8u);
			return;
		}
		constants[TRANSMISSION_BACKGROUND_SOURCE_SRV] = recording.Index(bindings.source);
		br::render::DispatchCompute(recording, bindings.pipeline, constants, (width + 31u) / 32u, (height + 31u) / 32u);
	}

private:
	uint32_t m_stage = 0u;
	uint32_t m_mipCount = 0u;
};

// The background's mips at the render resolution: the chain down to 1 x 1, at most TRANSMISSION_BACKGROUND_MIPS written.
inline uint32_t TransmissionBackgroundMipCount(DirectX::XMUINT2 resolution) {
	const uint32_t largest = std::max(std::max(resolution.x, resolution.y), 1u);
	return std::min<uint32_t>(static_cast<uint32_t>(std::bit_width(largest)), TRANSMISSION_BACKGROUND_MIPS);
}

inline void BuildTransmissionBackgroundPasses(org::RenderGraph* graph) {
	const auto resolution = SettingsManager::GetInstance().getSettingGetter<DirectX::XMUINT2>("renderResolution")();
	org::TextureDescription description;
	description.contentLifetime = rhi::ContentLifetime::Transient;
	description.channels = 4;
	description.format = rhi::Format::R16G16B16A16_Float;
	description.hasSRV = description.hasUAV = true;
	description.generateMipMaps = true;
	description.allowAlias = true;
	description.imageDimensions.emplace_back(resolution.x, resolution.y, 0, 0);
	auto texture = org::PixelBuffer::CreateSharedUnmaterialized(description);
	texture->SetName("Transmission background");
	graph->RegisterResource(Builtin::Color::TransmissionBackground, texture);
	const uint32_t mipCount = TransmissionBackgroundMipCount(resolution);
	for (uint32_t stage = 0; stage < 3u; ++stage) {
		graph->BuildPass<TransmissionBackgroundPass>(kTransmissionBackgroundPassNames[stage], stage, mipCount);
		graph->SetPassTechnique(kTransmissionBackgroundPassNames[stage], "Lighting::Transmission Background");
	}
}
