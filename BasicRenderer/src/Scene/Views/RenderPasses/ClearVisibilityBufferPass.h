#pragma once

#include <array>
#include <functional>

#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include "Runtime/Settings/SettingsManager.h"
#include <BasicRenderer/Diagnostics/OutputTypes.h>
#include "Resources/PixelBuffer.h"
#include "BuiltinResources.h"

struct ClearVisibilityBindings {
	struct Clear { org::DeclaredViewToken gpu, cpu; };
	std::array<Clear, 9> clears;
	org::DeclaredViewToken depth;
};

class ClearVisibilityBufferPass final
	: public org::TypedRenderGraphPass<ClearVisibilityBufferPass,
		org::EmptyPassFrameData, ClearVisibilityBindings> {
public:
	ClearVisibilityBufferPass() = default;

	ClearVisibilityBindings Declare(org::PassBuilder& builder) {
		ClearVisibilityBindings bindings{};
		const std::array resources{
			Builtin::PrimaryCamera::VisibilityTexture,
			Builtin::Surface::BaseColorOpacity,
			Builtin::Surface::NormalRoughness,
			Builtin::Surface::SpecularAo,
			Builtin::Surface::Emissive,
			Builtin::Surface::Motion,
			Builtin::Surface::Identity,
			Builtin::DebugVisualization,
			Builtin::Surface::SlabHeader };
		for (size_t i = 0; i < resources.size(); ++i) {
			auto clear = builder.UnorderedAccessClear(resources[i]);
			bindings.clears[i] = {clear.View(0), clear.View(1)};
		}
		bindings.depth = builder.DepthStencilClear(Builtin::PrimaryCamera::DepthTexture);
		return bindings;
	}

	// Kept recordings (M6 step 8): the clears are the same every run.
	void Revision(std::vector<uint64_t>&) const {}

	void ShutdownPass() {
		// Cleanup the render pass
	}
	static void Record(const ClearVisibilityBindings& bindings, org::PassRecordContext& context) {
		auto& commands = context.Commands();
		auto clear = [&](const ClearVisibilityBindings::Clear& token, bool integer, uint32_t integerValue = 0xFFFFFFFFu) {
			rhi::UavClearInfo info{};
			info.resource = context.Resolve(token.gpu);
			info.cpuVisible = context.View(token.cpu);
			info.shaderVisible = context.View(token.gpu);
			if (integer) {
				rhi::UavClearUint value{};
				value.v[0] = value.v[1] = integerValue;
				commands.ClearUavUint(info, value);
			} else {
				commands.ClearUavFloat(info, {});
			}
		};
		clear(bindings.clears[0], true);
		clear(bindings.clears[6], true);
		for (size_t i = 1; i < 6; ++i) clear(bindings.clears[i], false);
		clear(bindings.clears[7], true);
		// 0: no header, background (surfaceHeader.hlsli). Every surface writer writes its pixel's header, simple, complex or
		// domain (layout 7), so no covered pixel keeps the clear. The record offset and pool need no clear: only a complex
		// header leads a reader to them, and its writer wrote both.
		clear(bindings.clears[8], true, 0u);
		commands.ClearDepthStencilView(context.View(bindings.depth), true, false, 1.0f, 0);
	}

};
