#pragma once

// Test handles for pass bindings declared through org::modules::IModulePipelineService: wraps the renderer's own test pipelines
// and command signatures the way BasicRenderer's pipeline service does.

#include <memory>
#include <utility>

#include <ORGModuleServices/Modules/ModulePipelineService.h>

#include <BasicRenderer/Pipeline/PipelineDesc.h>

namespace br::tests {

	inline org::modules::ModulePipeline ModulePipelineOf(br::PipelineState state) {
		struct Source final : org::modules::IPipelineSource {
			explicit Source(br::PipelineState s) : state(std::move(s)) {}
			std::shared_ptr<const org::PipelineStatePayload> Bound() const override { return state.Bound(); }
			const org::PipelineStatePayload* Peek() const noexcept override { return state.PeekPayload(); }
			std::shared_ptr<const org::PipelineStatePayload> PayloadFor(org::BackendInstanceId device) const override { return state.GetPayload(device); }
			br::PipelineState state;
		};
		return org::modules::ModulePipeline(std::make_shared<const Source>(std::move(state)));
	}

	inline org::modules::ModuleCommandSignature ModuleSignatureOf(std::shared_ptr<const rhi::CommandSignaturePtr> signature) {
		struct Source final : org::modules::ICommandSignatureSource {
			explicit Source(std::shared_ptr<const rhi::CommandSignaturePtr> s) : signature(std::move(s)) {}
			std::shared_ptr<const rhi::CommandSignaturePtr> Primary() const override { return signature; }
			std::shared_ptr<const rhi::CommandSignaturePtr> signature;
		};
		return org::modules::ModuleCommandSignature(std::make_shared<const Source>(std::move(signature)));
	}

} // namespace br::tests
