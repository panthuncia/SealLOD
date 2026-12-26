// Every mip of a texture of one colour has that colour, in an sRGB texture too (GPU: one dispatch on a 256 x 256 texture).
// The production kernel (Utilities/mipmapping.hlsl, MipmapCSMain) runs as TextureFactory's MipmappingPass runs it: the source is
// read through the texture's sRGB view, the mips are written through UNORM views, and the sRGB flag asks for encoded output. The
// kernel reads mip 6 back to make mips 7 and up. The renderer's shader preprocessor and generated headers are not needed: the
// file's one include of them is replaced by the root constants it uses.
// WARP with BR_GPU_TESTS_WARP=1. Runs from the renderer's runtime directory (dxcompiler.dll).
// Returns 0 pass, 1 bug, 2 broken control or setup.
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "SlabGpuHarness.h"

namespace {

using slab_gpu_test::Check;
using slab_gpu_test::ComPtr;
using slab_gpu_test::MakeBuffer;
using slab_gpu_test::Require;

constexpr uint32_t kSize = 256, kMips = 9; // 256 .. 1: the kernel makes mips 1 to 8
constexpr uint32_t kValue = 128;

// MipmapSpdConstants, as the shader and TextureProcessingPasses.h declare it.
struct SpdConstants {
	uint32_t srcSize[2];
	uint32_t mips, numWorkGroups;
	uint32_t workGroupOffset[2];
	float invInputSize[2];
	uint32_t mipUavDescriptorIndices[12];
	uint32_t flags, srcMip, pad0, pad1;
};
static_assert(sizeof(SpdConstants) == 96);

std::vector<uint8_t> CompileKernel() {
	std::ifstream file(MIPMAPPING_SHADER, std::ios::binary);
	Require(file.good(), "mipmapping.hlsl is missing");
	std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
	const std::string include = "#include \"include/cbuffers.hlsli\"";
	const size_t at = text.find(include);
	Require(at != std::string::npos, "mipmapping.hlsl no longer includes cbuffers.hlsli");
	text.replace(at, include.size(),
		"cbuffer Constants : register(b0) { uint UintRootConstant0; uint UintRootConstant1; uint UintRootConstant2; uint UintRootConstant3; };");
	const std::filesystem::path path = std::filesystem::temp_directory_path() / "layout_mipmapping.hlsl";
	{
		std::ofstream out(path, std::ios::binary);
		out << text;
		Require(out.good(), "the shader could not be written");
	}
	auto shader = slab_gpu_test::CompileComputeShader(path.c_str(), { BR_SHADERS_DIR }, { L"MipmapCSMain=CSMain" }, nullptr, L"cs_6_6");
	std::error_code ignored;
	std::filesystem::remove(path, ignored);
	return shader;
}

void Transition(std::vector<D3D12_RESOURCE_BARRIER>& barriers, ID3D12Resource* resource, uint32_t subresource, D3D12_RESOURCE_STATES before,
	D3D12_RESOURCE_STATES after) {
	D3D12_RESOURCE_BARRIER barrier{};
	barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
	barrier.Transition = { resource, subresource, before, after };
	barriers.push_back(barrier);
}

// The red channel of each mip's first texel, with mip 0 filled with kValue.
std::array<uint32_t, kMips> MakeMips(const std::vector<uint8_t>& shader, bool srgb) {
	bool isWarp = false;
	ID3D12Device* const device = slab_gpu_test::TestDevice(isWarp);

	D3D12_ROOT_PARAMETER1 constants{};
	constants.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
	constants.Constants = { 0, 0, 4 };
	D3D12_VERSIONED_ROOT_SIGNATURE_DESC rootDesc{};
	rootDesc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
	rootDesc.Desc_1_1 = { 1, &constants, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED };
	ComPtr<ID3DBlob> blob, errors;
	Check(D3D12SerializeVersionedRootSignature(&rootDesc, &blob, &errors), "root signature");
	ComPtr<ID3D12RootSignature> root;
	Check(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)), "root");
	D3D12_COMPUTE_PIPELINE_STATE_DESC pipelineDesc{};
	pipelineDesc.pRootSignature = root.Get();
	pipelineDesc.CS = { shader.data(), shader.size() };
	ComPtr<ID3D12PipelineState> pipeline;
	Check(device->CreateComputePipelineState(&pipelineDesc, IID_PPV_ARGS(&pipeline)), "pipeline");

	D3D12_RESOURCE_DESC textureDesc{};
	textureDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	textureDesc.Width = kSize;
	textureDesc.Height = kSize;
	textureDesc.DepthOrArraySize = 1;
	textureDesc.MipLevels = kMips;
	textureDesc.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS;
	textureDesc.SampleDesc = { 1, 0 };
	textureDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
	D3D12_HEAP_PROPERTIES defaultHeap{};
	defaultHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
	ComPtr<ID3D12Resource> texture;
	Check(device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &textureDesc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&texture)),
		"texture");

	std::array<D3D12_PLACED_SUBRESOURCE_FOOTPRINT, kMips> footprints{};
	UINT64 bytes = 0;
	device->GetCopyableFootprints(&textureDesc, 0, kMips, 0, footprints.data(), nullptr, nullptr, &bytes);
	void* memory = nullptr;
	auto upload = MakeBuffer(device, D3D12_HEAP_TYPE_UPLOAD, bytes, D3D12_RESOURCE_STATE_GENERIC_READ);
	Check(upload->Map(0, nullptr, &memory), "map upload");
	std::memset(memory, static_cast<int>(kValue), bytes);
	upload->Unmap(0, nullptr);
	auto readback = MakeBuffer(device, D3D12_HEAP_TYPE_READBACK, bytes, D3D12_RESOURCE_STATE_COPY_DEST);

	// Heap: 0 the counter (UAV), 1 the source (SRV), 2 the constants (SRV), 3 and up mips 1 to 8 (UAVs).
	SpdConstants spd{};
	spd.srcSize[0] = spd.srcSize[1] = kSize;
	spd.mips = kMips - 1u;
	spd.numWorkGroups = (kSize / 64u) * (kSize / 64u);
	spd.invInputSize[0] = spd.invInputSize[1] = 1.0f / kSize;
	for (uint32_t i = 0; i < kMips - 1u; ++i) spd.mipUavDescriptorIndices[i] = 3u + i;
	for (uint32_t i = kMips - 1u; i < 12u; ++i) spd.mipUavDescriptorIndices[i] = 3u;
	spd.flags = srgb ? 1u : 0u;
	auto constantsBuffer = MakeBuffer(device, D3D12_HEAP_TYPE_UPLOAD, sizeof(spd), D3D12_RESOURCE_STATE_GENERIC_READ);
	Check(constantsBuffer->Map(0, nullptr, &memory), "map constants");
	std::memcpy(memory, &spd, sizeof(spd));
	constantsBuffer->Unmap(0, nullptr);
	auto zero = MakeBuffer(device, D3D12_HEAP_TYPE_UPLOAD, 4u, D3D12_RESOURCE_STATE_GENERIC_READ);
	Check(zero->Map(0, nullptr, &memory), "map zero");
	std::memset(memory, 0, 4u);
	zero->Unmap(0, nullptr);
	auto counter = MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, 4u, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);

	D3D12_DESCRIPTOR_HEAP_DESC heapDesc{ D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 3u + kMips - 1u, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0 };
	ComPtr<ID3D12DescriptorHeap> heap;
	Check(device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&heap)), "descriptor heap");
	const UINT step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
	D3D12_CPU_DESCRIPTOR_HANDLE slot = heap->GetCPUDescriptorHandleForHeapStart();
	D3D12_UNORDERED_ACCESS_VIEW_DESC counterView{};
	counterView.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
	counterView.Buffer.NumElements = 1;
	counterView.Buffer.StructureByteStride = 4;
	device->CreateUnorderedAccessView(counter.Get(), nullptr, &counterView, slot);
	slot.ptr += step;
	D3D12_SHADER_RESOURCE_VIEW_DESC sourceView{};
	sourceView.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
	sourceView.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	sourceView.Format = srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
	sourceView.Texture2D.MipLevels = 1; // mip 0 alone: the others are being written
	device->CreateShaderResourceView(texture.Get(), &sourceView, slot);
	slot.ptr += step;
	D3D12_SHADER_RESOURCE_VIEW_DESC constantsView{};
	constantsView.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
	constantsView.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	constantsView.Buffer.NumElements = 1;
	constantsView.Buffer.StructureByteStride = sizeof(spd);
	device->CreateShaderResourceView(constantsBuffer.Get(), &constantsView, slot);
	for (uint32_t mip = 1; mip < kMips; ++mip) {
		slot.ptr += step;
		D3D12_UNORDERED_ACCESS_VIEW_DESC view{};
		view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
		view.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		view.Texture2D.MipSlice = mip;
		device->CreateUnorderedAccessView(texture.Get(), nullptr, &view, slot);
	}

	ComPtr<ID3D12CommandAllocator> allocator;
	Check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COMPUTE, IID_PPV_ARGS(&allocator)), "allocator");
	ComPtr<ID3D12GraphicsCommandList> list;
	Check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COMPUTE, allocator.Get(), nullptr, IID_PPV_ARGS(&list)), "list");
	const auto buffered = [](ID3D12Resource* buffer, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& footprint) {
		D3D12_TEXTURE_COPY_LOCATION location{};
		location.pResource = buffer;
		location.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
		location.PlacedFootprint = footprint;
		return location;
	};
	const auto level = [&](uint32_t mip) {
		D3D12_TEXTURE_COPY_LOCATION location{};
		location.pResource = texture.Get();
		location.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
		location.SubresourceIndex = mip;
		return location;
	};
	const auto uploadLocation = buffered(upload.Get(), footprints[0]);
	const auto topLevel = level(0);
	list->CopyTextureRegion(&topLevel, 0, 0, 0, &uploadLocation, nullptr);
	list->CopyBufferRegion(counter.Get(), 0, zero.Get(), 0, 4u);
	std::vector<D3D12_RESOURCE_BARRIER> barriers;
	Transition(barriers, texture.Get(), 0, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	for (uint32_t mip = 1; mip < kMips; ++mip) Transition(barriers, texture.Get(), mip, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	Transition(barriers, counter.Get(), 0, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	list->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());

	ID3D12DescriptorHeap* heaps[] = { heap.Get() };
	list->SetDescriptorHeaps(1, heaps);
	list->SetComputeRootSignature(root.Get());
	list->SetPipelineState(pipeline.Get());
	const uint32_t rootConstants[4] = { 0u, 1u, 2u, 0u }; // counter, source, constants, the job's index in them
	list->SetComputeRoot32BitConstants(0, 4, rootConstants, 0);
	list->Dispatch(kSize / 64u, kSize / 64u, 1);

	barriers.clear();
	Transition(barriers, texture.Get(), 0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
	for (uint32_t mip = 1; mip < kMips; ++mip) Transition(barriers, texture.Get(), mip, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
	list->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
	for (uint32_t mip = 0; mip < kMips; ++mip) {
		const auto from = level(mip);
		const auto to = buffered(readback.Get(), footprints[mip]);
		list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
	}
	Check(list->Close(), "close");
	ComPtr<ID3D12Fence> fence;
	Check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "fence");
	ID3D12CommandQueue* const queue = slab_gpu_test::TestQueue(device);
	ID3D12CommandList* lists[] = { list.Get() };
	queue->ExecuteCommandLists(1, lists);
	Check(queue->Signal(fence.Get(), 1), "signal");
	Check(fence->SetEventOnCompletion(1, nullptr), "wait");
	Check(device->GetDeviceRemovedReason(), "device removed");

	std::array<uint32_t, kMips> values{};
	Check(readback->Map(0, nullptr, &memory), "map readback");
	for (uint32_t mip = 0; mip < kMips; ++mip) values[mip] = static_cast<const uint8_t*>(memory)[footprints[mip].Offset];
	readback->Unmap(0, nullptr);
	return values;
}

// The mips from first to last hold the source's value. One step of rounding each way, for the two conversions.
bool Holds(const std::array<uint32_t, kMips>& values, uint32_t first, uint32_t last) {
	for (uint32_t mip = first; mip <= last; ++mip) {
		if (values[mip] + 1u < kValue || values[mip] > kValue + 1u) return false;
	}
	return true;
}

void Print(const char* what, const std::array<uint32_t, kMips>& values) {
	std::printf("%s:", what);
	for (const uint32_t value : values) std::printf(" %u", value);
	std::puts("");
}

int Run() {
	const std::vector<uint8_t> shader = CompileKernel();
	const auto linear = MakeMips(shader, false), srgb = MakeMips(shader, true);
	Print("linear texture, mips 0 to 8", linear);
	Print("sRGB texture, mips 0 to 8", srgb);
	if (!Holds(linear, 0, kMips - 1u) || !Holds(srgb, 0, 6)) {
		std::puts("CONTROL BROKEN: a linear texture's mips, or mips 0 to 6 of an sRGB one, do not hold the source's value");
		return 2;
	}
	std::puts("CONTROL ok: every mip of the linear texture and mips 1 to 6 of the sRGB one hold the source's value");
	if (!Holds(srgb, 7, kMips - 1u)) {
		std::printf("BUG layout-3: expected mips 7 and 8 of an sRGB texture of value %u to be %u, got %u and %u\n", kValue, kValue, srgb[7], srgb[8]);
		return 1;
	}
	std::puts("PASS");
	return 0;
}

} // namespace

int main() {
	int result = 2;
	try {
		result = Run();
	} catch (const std::exception& e) {
		std::printf("CONTROL BROKEN: setup threw: %s\n", e.what());
	}
	std::fflush(stdout);
	return result;
}
