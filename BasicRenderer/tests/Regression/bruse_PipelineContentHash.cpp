// bruse-F4 (CPU). PipelineLibrary::Acquire returns the existing pipeline when br::PipelineContentHash of two descriptions is equal,
// without comparing the descriptions. PipelineLibrary.h states the contract: "A description's identity: everything that
// affects the pipeline." Every field below reaches the device's pipeline or layout (rhi.h documents each), so two
// descriptions that differ in it must have different hashes.
#include "Pipeline/PipelineState/PipelineLibrary.h"

#include "bruse_test_support.h"

#include <utility>

namespace {

br::GraphicsPipelineDesc Graphics() {
	br::GraphicsPipelineDesc desc;
	desc.name = "bruse";
	desc.vertex = br::PipelineShaderSource{L"a.hlsl", L"VS", L"vs_6_6"};
	desc.pixel = br::PipelineShaderSource{L"a.hlsl", L"PS", L"ps_6_6"};
	desc.raster = rhi::RasterState{};
	desc.blend = rhi::BlendState{};
	desc.depth = rhi::DepthStencilState{};
	return desc;
}

template<class Change>
uint64_t GraphicsHash(Change&& change) {
	auto desc = Graphics();
	change(desc);
	return br::PipelineContentHash(br::PipelineDesc{std::move(desc)});
}

// A compute pipeline with a custom layout of one range.
uint64_t LayoutHash(uint32_t binding, bool shaderResources) {
	rhi::LayoutBindingRange range{};
	range.binding = binding;
	range.source = rhi::LayoutRangeSource::PushIndex;
	range.shaderResources = shaderResources;
	br::PipelineLayoutSpec spec;
	spec.ranges.push_back(range);
	br::ComputePipelineDesc desc;
	desc.name = "bruse";
	desc.shader = br::PipelineShaderSource{L"a.hlsl", L"CS", L"cs_6_6"};
	desc.layout = br::PipelineLayoutRef::Custom(std::move(spec));
	return br::PipelineContentHash(br::PipelineDesc{std::move(desc)});
}

int Test() {
	const auto base = GraphicsHash([](auto&) {});
	if (!bruse::Control(base == GraphicsHash([](auto&) {}), "equal graphics descriptions have equal hashes")) return bruse::kBroken;
	if (!bruse::Control(base != GraphicsHash([](auto& d) { d.raster->cull = rhi::CullMode::None; }), "the cull mode is in the hash"))
		return bruse::kBroken;
	if (!bruse::Control(LayoutHash(0, false) == LayoutHash(0, false), "equal layouts have equal hashes")) return bruse::kBroken;
	if (!bruse::Control(LayoutHash(0, false) != LayoutHash(1, false), "a layout range's binding is in the hash")) return bruse::kBroken;

	int missing = 0;
	const auto expectDifferent = [&](bool different, const char* field) {
		if (different) return;
		std::printf("BUG F4: expected a different hash when %s differs, got the same hash\n", field);
		++missing;
	};
	expectDifferent(base != GraphicsHash([](auto& d) { d.raster->depthClip = false; }), "RasterState::depthClip");
	expectDifferent(base != GraphicsHash([](auto& d) { d.raster->viewportCount = 2; }), "RasterState::viewportCount");
	expectDifferent(base != GraphicsHash([](auto& d) { d.depth->stencilEnable = true; }), "DepthStencilState::stencilEnable");
	expectDifferent(base != GraphicsHash([](auto& d) { d.depth->stencilWriteMask = 0x0F; }), "DepthStencilState::stencilWriteMask");
	expectDifferent(base != GraphicsHash([](auto& d) { d.blend->logicOpEnable = true; }), "BlendState::logicOpEnable");
	expectDifferent(base != GraphicsHash([](auto& d) { d.blend->sampleMask = 1u; }), "BlendState::sampleMask");
	expectDifferent(LayoutHash(0, false) != LayoutHash(0, true), "LayoutBindingRange::shaderResources");
	return missing ? bruse::kBug : bruse::kPass;
}

} // namespace

int main() { return bruse::Run(&Test); }
