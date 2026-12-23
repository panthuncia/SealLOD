#pragma once

#include <d3d12.h>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include <BasicRenderer/Extensions/IndirectCommand.h>
#include <BasicRenderer/Extensions/ShaderBuffers.h>
#include <BasicRenderer/Pipeline/PipelineDesc.h>

// BasicRenderer's shared pipeline and command signature descriptions, and the declarations a pass makes with them.
namespace br::render {

// A pipeline of the pass, by description. BasicRenderer's pipeline library builds it on the primary device (ORG builds no
// pipelines); the renderer waits for every pipeline a graph build declared before the graph's first frame. Declaring the
// same description again returns the same pipeline, so call this from Declare and bind the handle in Record.
br::PipelineState DeclarePipeline(br::PipelineDesc desc);
// As DeclarePipeline, for a command signature: hand the handle to RecordingContext::ExecuteIndirect.
br::CommandSignatureState DeclareCommandSignature(br::CommandSignatureDesc desc);

// A compute pipeline on the standard compute layout.
inline br::ComputePipelineDesc ComputePipeline(std::wstring path, std::wstring entry, std::string name,
	std::vector<br::PipelineShaderDefine> defines = {}) {
	br::ComputePipelineDesc desc;
	desc.shader = {std::move(path), std::move(entry)};
	desc.name = std::move(name);
	desc.defines = std::move(defines);
	return desc;
}

// TextureFactory's GPU block compressors (BC7CompressionPass): BC7 mode 6, or BC6H for HDR textures (the prefiltered
// environment cache). The preprocess compiles both (PrecompileRecordedShaderArtifacts), so the job that first needs one
// compiles nothing.
inline br::ComputePipelineDesc TextureBlockCompressionPipeline(bool bc6h) {
	return bc6h ? ComputePipeline(L"shaders/Utilities/bc6h_compress.hlsl", L"BC6HCompressCS", "BC6HCompression")
	            : ComputePipeline(L"shaders/Utilities/bc7_compress_mode6.hlsl", L"BC7CompressMode6CS", "BC7Compression[Mode6]");
}

// The host's ray hit defines every pipeline that traces CLod's BVH compiles with (org::clod::CLodHostRayHitDefines: the material
// program table's coverage dispatch, OP6.3c). Read at each declaration; BrCLodHost.cpp.
std::vector<br::PipelineShaderDefine> CLodRtHitDefines();
// Whether a compute shader is one of the pipelines that compile with them (the preprocess compiles those again with a content
// dispatch: ShaderArtifactCompilation.cpp). Keep it with the passes: RayTracedShadowPass, RayTracedSubsurfacePass, RayTracedReflectionsPass, the lens
// flare's sources, stochastic lighting's trace and reference (BrStochastic.cpp), CLod's ray traced visibility.
bool CLodRtHitShader(const std::wstring& file, const std::wstring& target);

// A compute pipeline with ray queries against clusters (CLod's BVH), which need shader model 6.10, with the ray hit defines.
inline br::ComputePipelineDesc CLodRtComputePipeline(std::wstring path, std::wstring entry, std::string name) {
	br::ComputePipelineDesc desc = ComputePipeline(std::move(path), std::move(entry), std::move(name), CLodRtHitDefines());
	desc.shader.target = L"cs_6_10";
	return desc;
}

// The ray traced subsurface pass's two dispatches (RayTracedSubsurfacePass.h). A runtime adds the pass when content first has a
// SUBSURFACE extension, so the preprocess compiles both from here, the trace with each ray hit variant's defines, at full and at
// half rate (ShaderArtifactCompilation.cpp).
inline br::ComputePipelineDesc RayTracedSubsurfaceTracePipeline(std::vector<br::PipelineShaderDefine> rayHitDefines, bool halfRate) {
	if (halfRate) rayHitDefines.push_back({ L"RT_SUBSURFACE_HALF_RATE", L"1" });
	br::ComputePipelineDesc desc = ComputePipeline(L"Shaders/Lighting/rayTracedSubsurface.hlsl", L"RtSubsurfaceTraceCS",
		"CLod.RayTracing.SubsurfaceTrace.PSO", std::move(rayHitDefines));
	desc.shader.target = L"cs_6_10";
	return desc;
}
inline br::ComputePipelineDesc RayTracedSubsurfaceResolvePipeline() {
	return ComputePipeline(L"Shaders/Lighting/rayTracedSubsurfaceResolve.hlsl", L"RtSubsurfaceResolveCS", "RayTracing.SubsurfaceResolve.PSO");
}

inline br::CommandSignatureDesc RawDispatchCommandSignature() {
	br::CommandSignatureDesc desc;
	desc.args = {{.kind = rhi::IndirectArgKind::Dispatch}};
	desc.byteStride = sizeof(D3D12_DISPATCH_ARGUMENTS);
	desc.name = "RawDispatch";
	return desc;
}

// A dispatch with its leading root constants in the indirect root parameter, as DispatchIndirectCommand and its relatives lay out.
inline br::CommandSignatureDesc ConstantsDispatchCommandSignature(uint32_t constantCount, uint32_t byteStride, std::string name) {
	br::CommandSignatureDesc desc;
	desc.args = {
		{.kind = rhi::IndirectArgKind::Constant, .u = {.rootConstants = {IndirectCommandSignatureRootSignatureIndex, 0, constantCount}}},
		{.kind = rhi::IndirectArgKind::Dispatch},
	};
	desc.byteStride = byteStride;
	desc.name = std::move(name);
	return desc;
}

inline br::CommandSignatureDesc DispatchCommandSignature() {
	return ConstantsDispatchCommandSignature(3, sizeof(DispatchIndirectCommand), "Dispatch");
}
inline br::CommandSignatureDesc MaterialEvaluationCommandSignature() {
	return ConstantsDispatchCommandSignature(4, sizeof(MaterialEvaluationIndirectCommand), "MaterialEvaluation");
}
// Mesh dispatch with leading root constants, on the graphics layout.
inline br::CommandSignatureDesc DispatchMeshCommandSignature() {
	auto desc = ConstantsDispatchCommandSignature(3, sizeof(DispatchMeshIndirectCommand), "DispatchMesh");
	desc.args.back().kind = rhi::IndirectArgKind::DispatchMesh;
	desc.layout = br::PipelineLayoutRef::StandardGraphics();
	return desc;
}

} // namespace br::render
