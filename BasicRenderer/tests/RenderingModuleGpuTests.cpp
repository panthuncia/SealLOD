// Compute shaders of the rendering modules on the GPU (WARP with BR_GPU_TESTS_WARP=1), without a graph: the test makes the
// resources and records the dispatches the module's pass records. Runs from the renderer's runtime directory, over the staged
// shaders.
//   depth-pyramid   every mip against a CPU reduction, on both sides of one SPD dispatch's 4096 texels
//   terrain-reset   the RVT's frame reset: a content change drops every page, the same content keeps every page
//   terrain-dielectric   a layer's specular level times its RMAOS alpha as the F0 of the direct evaluation, of the layer samples
//                   and of a page; default terrain keeps 0.04 exactly and its pages' colour blocks
// An argument names the one to run; none runs them all.
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cmath>
#include <cstring>
#include <functional>
#include <string>
#include <type_traits>
#include <vector>

#include "SlabGpuHarness.h"

#include <ORGTerrainRVT/TerrainGpuTypes.h>

#include "DepthPyramidPlan.h"

namespace {

using slab_gpu_test::Check;
using slab_gpu_test::ComPtr;
using slab_gpu_test::MakeBuffer;
using slab_gpu_test::Require;

constexpr uint32_t kRootConstants = 48; // MiscUintRootConstants (orgModuleAbi.hlsli)
using Constants = std::array<uint32_t, kRootConstants>;

// The module ABI's b4 constants and a directly indexed descriptor heap, and one command list at a time.
class Gpu {
public:
	Gpu() {
		device = slab_gpu_test::TestDevice(isWarp);
		D3D12_ROOT_PARAMETER1 constants{};
		constants.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
		constants.Constants = { 4, 0, kRootConstants };
		D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{};
		desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
		desc.Desc_1_1 = { 1, &constants, 0, nullptr,
			D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED | D3D12_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED };
		ComPtr<ID3DBlob> blob, errors;
		Check(D3D12SerializeVersionedRootSignature(&desc, &blob, &errors), "root signature");
		Check(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)), "root");
		D3D12_DESCRIPTOR_HEAP_DESC heapDesc{ D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 64, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0 };
		Check(device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&heap)), "descriptor heap");
		// One sampler, linear and wrapping: the terrain layers'.
		D3D12_DESCRIPTOR_HEAP_DESC samplerHeapDesc{ D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, 1, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0 };
		Check(device->CreateDescriptorHeap(&samplerHeapDesc, IID_PPV_ARGS(&samplers)), "sampler heap");
		D3D12_SAMPLER_DESC sampler{};
		sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
		sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
		sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
		sampler.MaxLOD = D3D12_FLOAT32_MAX;
		device->CreateSampler(&sampler, samplers->GetCPUDescriptorHandleForHeapStart());
		Check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "fence");
	}

	D3D12_CPU_DESCRIPTOR_HANDLE Slot(uint32_t index) const {
		D3D12_CPU_DESCRIPTOR_HANDLE handle = heap->GetCPUDescriptorHandleForHeapStart();
		handle.ptr += size_t{ index } * device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
		return handle;
	}

	ComPtr<ID3D12PipelineState> Pipeline(const std::vector<uint8_t>& shader) const {
		D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
		desc.pRootSignature = root.Get();
		desc.CS = { shader.data(), shader.size() };
		ComPtr<ID3D12PipelineState> pipeline;
		Check(device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&pipeline)), "pipeline");
		return pipeline;
	}

	// Records, submits and waits.
	void Run(const std::function<void(ID3D12GraphicsCommandList&)>& record) {
		ComPtr<ID3D12CommandAllocator> allocator;
		Check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COMPUTE, IID_PPV_ARGS(&allocator)), "allocator");
		ComPtr<ID3D12GraphicsCommandList> list;
		Check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COMPUTE, allocator.Get(), nullptr, IID_PPV_ARGS(&list)), "list");
		ID3D12DescriptorHeap* heaps[] = { heap.Get(), samplers.Get() };
		list->SetDescriptorHeaps(2, heaps);
		list->SetComputeRootSignature(root.Get());
		record(*list.Get());
		Check(list->Close(), "close");
		ID3D12CommandQueue* const queue = slab_gpu_test::TestQueue(device);
		ID3D12CommandList* lists[] = { list.Get() };
		queue->ExecuteCommandLists(1, lists);
		Check(queue->Signal(fence.Get(), ++fenceValue), "signal");
		HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
		Check(fence->SetEventOnCompletion(fenceValue, event), "event");
		if (WaitForSingleObject(event, 45000) != WAIT_OBJECT_0) {
			std::fputs("GPU work did not finish within 45 s\n", stderr);
			std::fflush(stderr);
			std::_Exit(1);
		}
		CloseHandle(event);
		Check(device->GetDeviceRemovedReason(), "device removed");
	}

	static void Dispatch(ID3D12GraphicsCommandList& list, ID3D12PipelineState* pipeline, const Constants& constants, uint32_t x, uint32_t y, uint32_t z) {
		list.SetPipelineState(pipeline);
		list.SetComputeRoot32BitConstants(0, kRootConstants, constants.data(), 0);
		list.Dispatch(x, y, z);
		D3D12_RESOURCE_BARRIER barrier{};
		barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
		list.ResourceBarrier(1, &barrier);
	}

	static D3D12_RESOURCE_BARRIER Transition(ID3D12Resource* resource, uint32_t subresource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
		D3D12_RESOURCE_BARRIER barrier{};
		barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
		barrier.Transition = { resource, subresource, before, after };
		return barrier;
	}

	bool isWarp = false;
	ID3D12Device* device = nullptr;
	ComPtr<ID3D12RootSignature> root;
	ComPtr<ID3D12DescriptorHeap> heap;
	ComPtr<ID3D12DescriptorHeap> samplers;
	ComPtr<ID3D12Fence> fence;
	uint64_t fenceValue = 0;
};

// ---- Depth pyramid.

struct PyramidCase {
	uint32_t width, height, slices = 1;
	bool reset = true; // the counters, as the module's Record does before the reductions
};

uint32_t PipelineIndex(bool array, bool continues) { return (array ? 1u : 0u) | (continues ? 2u : 0u); }

void TestDepthPyramid(Gpu& gpu) {
	std::array<ComPtr<ID3D12PipelineState>, 4> pipelines;
	for (const bool array : { false, true }) {
		for (const bool continues : { false, true }) {
			std::vector<std::wstring> defines = { L"DepthPyramidCS=CSMain" };
			if (array) {
				defines.push_back(L"DEPTH_PYRAMID_ARRAY=1");
			}
			if (continues) {
				defines.push_back(L"DEPTH_PYRAMID_CONTINUE=1");
			}
			pipelines[PipelineIndex(array, continues)] = gpu.Pipeline(slab_gpu_test::CompileComputeShader(DEPTH_PYRAMID_SHADER,
				std::vector<std::wstring>{ GPU_TEST_INCLUDE_DIR, MODULE_ABI_INCLUDE_DIR }, defines, nullptr, L"cs_6_6"));
		}
	}

	const auto resetCounters = gpu.Pipeline(slab_gpu_test::CompileComputeShader(DEPTH_PYRAMID_SHADER,
		std::vector<std::wstring>{ GPU_TEST_INCLUDE_DIR, MODULE_ABI_INCLUDE_DIR }, std::vector<std::wstring>{ L"DepthPyramidResetCountersCS=CSMain" }, nullptr, L"cs_6_6"));

	const PyramidCase cases[] = {
		{ 1, 1 }, { 5, 3 }, { 64, 64 }, { 100, 700 }, { 1920, 1080 }, { 4096, 2048 }, { 4096, 4096 }, { 333, 4000, 3 }, // one dispatch
		{ 4097, 100 }, { 5120, 1440 }, { 90, 5000 }, { 5120, 2880 }, { 8192, 8192 }, { 16384, 65 }, { 4200, 1000, 2 },   // two
		{ 1920, 1080, 1, false }, // the control: without the reset, what the counters start at costs the coarse mips
	};
	uint32_t failures = 0;
	for (const PyramidCase& test : cases) {
		const uint32_t width = std::bit_ceil(test.width), height = std::bit_ceil(test.height);
		const uint32_t mipLevels = std::bit_width(std::max(width, height));
		const uint32_t mips = std::min(mipLevels - 1u, org::depthpyramid::kMaxGeneratedMips);
		const bool array = test.slices > 1u;

		D3D12_HEAP_PROPERTIES defaultHeap{};
		defaultHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
		D3D12_RESOURCE_DESC desc{};
		desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
		desc.Width = width;
		desc.Height = height;
		desc.DepthOrArraySize = static_cast<UINT16>(test.slices);
		desc.MipLevels = static_cast<UINT16>(mipLevels);
		desc.Format = DXGI_FORMAT_R32_FLOAT;
		desc.SampleDesc.Count = 1;
		desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
		ComPtr<ID3D12Resource> texture;
		Check(gpu.device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&texture)),
			"depth texture");
		const uint32_t subresources = mipLevels * test.slices;
		std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> footprints(subresources);
		UINT64 bytes = 0;
		gpu.device->GetCopyableFootprints(&desc, 0, subresources, 0, footprints.data(), nullptr, nullptr, &bytes);

		// Every mip starts at a value the reduction never makes, so an unwritten texel shows. Mip 0's real texels are positive
		// depths; its padding holds a value above them all, which must not reach a mip.
		constexpr float kUnwritten = -7.0f, kPadding = 1.0e9f;
		auto upload = MakeBuffer(gpu.device, D3D12_HEAP_TYPE_UPLOAD, bytes, D3D12_RESOURCE_STATE_GENERIC_READ);
		std::vector<std::vector<float>> expected(subresources);
		void* uploadMemory = nullptr;
		Check(upload->Map(0, nullptr, &uploadMemory), "map upload");
		uint32_t random = test.width * 7919u + test.height;
		for (uint32_t s = 0; s < test.slices; ++s) {
			for (uint32_t mip = 0; mip < mipLevels; ++mip) {
				const uint32_t w = std::max(1u, width >> mip), h = std::max(1u, height >> mip);
				const auto& footprint = footprints[s * mipLevels + mip];
				std::vector<float>& reference = expected[s * mipLevels + mip];
				reference.resize(size_t{ w } * h, 0.0f);
				std::vector<float> row(w, kUnwritten);
				for (uint32_t y = 0; y < h; ++y) {
					if (mip == 0u) {
						for (uint32_t x = 0; x < w; ++x) {
							const bool real = x < test.width && y < test.height;
							random = random * 1664525u + 1013904223u;
							const float depth = 1.0f + static_cast<float>(random >> 12);
							row[x] = real ? depth : kPadding;
							reference[size_t{ y } * w + x] = real ? depth : 0.0f;
						}
					}
					std::memcpy(static_cast<uint8_t*>(uploadMemory) + footprint.Offset + size_t{ y } * footprint.Footprint.RowPitch, row.data(), w * sizeof(float));
				}
				if (mip != 0u) {
					const std::vector<float>& finer = expected[s * mipLevels + mip - 1u];
					const uint32_t fw = std::max(1u, width >> (mip - 1u)), fh = std::max(1u, height >> (mip - 1u));
					for (uint32_t y = 0; y < fh; ++y) {
						for (uint32_t x = 0; x < fw; ++x) {
							float& texel = reference[size_t{ std::min(y / 2u, h - 1u) } * w + std::min(x / 2u, w - 1u)];
							texel = std::max(texel, finer[size_t{ y } * fw + x]);
						}
					}
				}
			}
		}
		upload->Unmap(0, nullptr);

		// Slot 0: the counters; 1: mip 0 (SRV); 2 + i: the UAV of mip 1 + i.
		// The counters start at what reused memory may hold: more than any dispatch has work groups.
		auto counters = MakeBuffer(gpu.device, D3D12_HEAP_TYPE_DEFAULT, test.slices * 4u, D3D12_RESOURCE_STATE_COPY_DEST,
			D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
		auto garbage = MakeBuffer(gpu.device, D3D12_HEAP_TYPE_UPLOAD, test.slices * 4u, D3D12_RESOURCE_STATE_GENERIC_READ);
		void* garbageMemory = nullptr;
		Check(garbage->Map(0, nullptr, &garbageMemory), "map counters");
		std::fill_n(static_cast<uint32_t*>(garbageMemory), test.slices, 100000u);
		garbage->Unmap(0, nullptr);
		D3D12_UNORDERED_ACCESS_VIEW_DESC counterView{};
		counterView.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
		counterView.Buffer.NumElements = test.slices;
		counterView.Buffer.StructureByteStride = 4;
		gpu.device->CreateUnorderedAccessView(counters.Get(), nullptr, &counterView, gpu.Slot(0));
		D3D12_SHADER_RESOURCE_VIEW_DESC source{};
		source.Format = DXGI_FORMAT_R32_FLOAT;
		source.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		if (array) {
			source.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
			source.Texture2DArray.MipLevels = 1;
			source.Texture2DArray.ArraySize = test.slices;
		} else {
			source.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
			source.Texture2D.MipLevels = 1;
		}
		gpu.device->CreateShaderResourceView(texture.Get(), &source, gpu.Slot(1));
		for (uint32_t i = 0; i < mips; ++i) {
			D3D12_UNORDERED_ACCESS_VIEW_DESC view{};
			view.Format = DXGI_FORMAT_R32_FLOAT;
			if (array) {
				view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
				view.Texture2DArray = { i + 1u, 0, test.slices, 0 };
			} else {
				view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
				view.Texture2D = { i + 1u, 0 };
			}
			gpu.device->CreateUnorderedAccessView(texture.Get(), nullptr, &view, gpu.Slot(2u + i));
		}

		const org::depthpyramid::detail::Plan plan = org::depthpyramid::detail::PlanReduction(width, height, test.width, test.height, mips);
		const uint32_t dispatches = mips == 0u ? 0u : std::max(width, height) <= 4096u ? 1u : 2u;
		if (plan.count != dispatches) {
			++failures;
			std::fprintf(stderr, "depth pyramid %ux%u: %u dispatches, expected %u\n", test.width, test.height, plan.count, dispatches);
		}
		auto readback = MakeBuffer(gpu.device, D3D12_HEAP_TYPE_READBACK, bytes, D3D12_RESOURCE_STATE_COPY_DEST);
		gpu.Run([&](ID3D12GraphicsCommandList& list) {
			const auto textureLocation = [&](uint32_t subresource) {
				D3D12_TEXTURE_COPY_LOCATION location{};
				location.pResource = texture.Get();
				location.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
				location.SubresourceIndex = subresource;
				return location;
			};
			const auto bufferLocation = [&](ID3D12Resource* buffer, uint32_t subresource) {
				D3D12_TEXTURE_COPY_LOCATION location{};
				location.pResource = buffer;
				location.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
				location.PlacedFootprint = footprints[subresource];
				return location;
			};
			const auto transition = [&](bool toCopy) {
				std::vector<D3D12_RESOURCE_BARRIER> barriers;
				for (uint32_t i = 0; i < subresources; ++i) {
					const D3D12_RESOURCE_STATES state = i % mipLevels == 0u ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
					barriers.push_back(Gpu::Transition(texture.Get(), i, toCopy ? state : D3D12_RESOURCE_STATE_COPY_DEST, toCopy ? D3D12_RESOURCE_STATE_COPY_SOURCE : state));
				}
				list.ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
			};
			for (uint32_t i = 0; i < subresources; ++i) {
				const auto to = textureLocation(i), from = bufferLocation(upload.Get(), i);
				list.CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
			}
			transition(false);
			list.CopyBufferRegion(counters.Get(), 0, garbage.Get(), 0, test.slices * 4u);
			const auto countersReady = Gpu::Transition(counters.Get(), 0, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
			list.ResourceBarrier(1, &countersReady);
			// As the module's Record does.
			if (test.reset) {
				Gpu::Dispatch(list, resetCounters.Get(), Constants{}, test.slices, 1, 1);
			}
			for (uint32_t step = 0; step < plan.count; ++step) {
				const auto& dispatch = plan.dispatches[step];
				Constants constants{};
				constants[0] = 0u;
				constants[1] = step == 0u ? 1u : 2u + dispatch.source - 1u;
				constants[2] = dispatch.mips;
				constants[3] = dispatch.groupsX * dispatch.groupsY;
				constants[6] = dispatch.validWidth;
				constants[7] = dispatch.validHeight;
				for (uint32_t i = 0; i < org::depthpyramid::detail::kDispatchMips; ++i) {
					constants[8u + i] = 2u + dispatch.source + std::min(i, dispatch.mips - 1u);
				}
				Gpu::Dispatch(list, pipelines[PipelineIndex(array, step != 0u)].Get(), constants, dispatch.groupsX, dispatch.groupsY, test.slices);
			}
			transition(true);
			for (uint32_t i = 0; i < subresources; ++i) {
				const auto to = bufferLocation(readback.Get(), i), from = textureLocation(i);
				list.CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
			}
		});

		void* result = nullptr;
		Check(readback->Map(0, nullptr, &result), "map readback");
		uint32_t wrongMips = 0;
		for (uint32_t i = 0; i < subresources; ++i) {
			const uint32_t mip = i % mipLevels;
			if (mip == 0u) {
				continue;
			}
			const uint32_t w = std::max(1u, width >> mip), h = std::max(1u, height >> mip);
			uint64_t wrong = 0, unwritten = 0;
			for (uint32_t y = 0; y < h; ++y) {
				std::vector<float> row(w);
				std::memcpy(row.data(), static_cast<const uint8_t*>(result) + footprints[i].Offset + size_t{ y } * footprints[i].Footprint.RowPitch, w * sizeof(float));
				for (uint32_t x = 0; x < w; ++x) {
					wrong += row[x] != expected[i][size_t{ y } * w + x];
					unwritten += row[x] == kUnwritten;
				}
			}
			wrongMips += wrong != 0u;
			if (wrong && test.reset) {
				++failures;
				std::fprintf(stderr, "depth pyramid %ux%u (padded %ux%u) slice %u mip %u: %llu of %llu texels wrong, %llu unwritten\n", test.width, test.height, width,
					height, i / mipLevels, mip, static_cast<unsigned long long>(wrong), static_cast<unsigned long long>(uint64_t{ w } * h),
					static_cast<unsigned long long>(unwritten));
			}
		}
		readback->Unmap(0, nullptr);
		if (!test.reset && wrongMips == 0u) {
			++failures;
			std::fputs("depth pyramid: the control, counters that do not start at zero, went unnoticed\n", stderr);
		}
	}
	Require(failures == 0u, "every mip of every depth pyramid equals the reference");
	std::printf("depth-pyramid: %zu sizes\n", std::size(cases));
}

// ---- Terrain RVT frame reset.

// terrain_rvt_frame_test.hlsl's order.
enum TerrainSlot : uint32_t { Info, ClipInfos, PageTable, PageKeys, PhysicalPageOwner, PhysicalPageAtlas, RequestMasks, Counters, Stats, Sets, FrameConstants, SlotCount };

// CPU-visible memory the shaders write too, so the test reads and seeds the state in place.
ComPtr<ID3D12Resource> SharedBuffer(ID3D12Device* device, size_t bytes, uint8_t*& mapped) {
	D3D12_HEAP_PROPERTIES properties{};
	properties.Type = D3D12_HEAP_TYPE_CUSTOM;
	properties.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_WRITE_BACK;
	properties.MemoryPoolPreference = D3D12_MEMORY_POOL_L0;
	D3D12_RESOURCE_DESC desc{};
	desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	desc.Width = bytes;
	desc.Height = 1;
	desc.DepthOrArraySize = 1;
	desc.MipLevels = 1;
	desc.SampleDesc.Count = 1;
	desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
	ComPtr<ID3D12Resource> resource;
	Check(device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&resource)), "shared buffer");
	void* memory = nullptr;
	Check(resource->Map(0, nullptr, &memory), "map shared buffer");
	mapped = static_cast<uint8_t*>(memory);
	std::memset(mapped, 0, bytes);
	return resource;
}

void TestTerrainReset(Gpu& gpu) {
	using namespace org::terrain::gpu;
	const auto compile = [&](const wchar_t* entry) {
		return gpu.Pipeline(slab_gpu_test::CompileComputeShader(TERRAIN_RVT_FRAME_TEST_SHADER, std::vector<std::wstring>{ TERRAIN_HOST_STUB_DIR, GPU_TEST_INCLUDE_DIR, MODULE_ABI_INCLUDE_DIR },
			{ std::wstring(entry) + L"=CSMain" }, nullptr, L"cs_6_6"));
	};
	const auto reset = compile(L"TerrainRvtFrameResetCS");
	const auto publish = compile(L"TerrainRvtPublishInfoCS");

	constexpr uint32_t kResolution = 64, kClipLevels = 8, kSets = 4, kClips = kClipLevels * kSets, kEntries = kClips * kResolution * kResolution;
	constexpr uint32_t kPagesWide = 32, kPhysicalPages = kPagesWide * kPagesWide;
	struct Buffer {
		uint32_t count, stride;
	};
	const std::array<Buffer, SlotCount> layout = { { { 1, sizeof(TerrainRvtInfo) }, { kClips, sizeof(TerrainRvtClipInfo) }, { kEntries, 4 },
		{ kEntries, sizeof(TerrainRvtPageTag) }, { kPhysicalPages, 16 }, { kPhysicalPages, sizeof(TerrainRvtPhysicalPageAtlasInfo) }, { kEntries, 4 },
		{ TERRAIN_RVT_COUNTER_COUNT, 4 }, { 1, sizeof(TerrainRvtStats) }, { kSets, sizeof(TerrainSetInfo) }, { 1, 256 } } };
	std::array<ComPtr<ID3D12Resource>, SlotCount> buffers;
	std::array<uint8_t*, SlotCount> memory{};
	for (uint32_t slot = 0; slot < SlotCount; ++slot) {
		buffers[slot] = SharedBuffer(gpu.device, size_t{ layout[slot].count } * layout[slot].stride, memory[slot]);
		if (slot == FrameConstants) {
			const D3D12_CONSTANT_BUFFER_VIEW_DESC view{ buffers[slot]->GetGPUVirtualAddress(), 256 };
			gpu.device->CreateConstantBufferView(&view, gpu.Slot(slot));
		} else if (slot == Sets) {
			D3D12_SHADER_RESOURCE_VIEW_DESC view{};
			view.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
			view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
			view.Buffer.NumElements = layout[slot].count;
			view.Buffer.StructureByteStride = layout[slot].stride;
			gpu.device->CreateShaderResourceView(buffers[slot].Get(), &view, gpu.Slot(slot));
		} else {
			D3D12_UNORDERED_ACCESS_VIEW_DESC view{};
			view.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
			view.Buffer.NumElements = layout[slot].count;
			view.Buffer.StructureByteStride = layout[slot].stride;
			gpu.device->CreateUnorderedAccessView(buffers[slot].Get(), nullptr, &view, gpu.Slot(slot));
		}
	}
	auto& info = *reinterpret_cast<TerrainRvtInfo*>(memory[Info]);
	auto* pageTable = reinterpret_cast<uint32_t*>(memory[PageTable]);
	auto* tags = reinterpret_cast<TerrainRvtPageTag*>(memory[PageKeys]);
	auto* owners = reinterpret_cast<std::array<uint32_t, 4>*>(memory[PhysicalPageOwner]);
	auto* counters = reinterpret_cast<uint32_t*>(memory[Counters]);
	auto& frame = *reinterpret_cast<TerrainFrameConstants*>(memory[FrameConstants]);
	auto& set = *reinterpret_cast<TerrainSetInfo*>(memory[Sets]);
	set.regionCountX = set.regionCountY = 64;
	set.regionCount = 64 * 64;
	set.regionSizeWorld = 4096.0f;

	Constants constants{};
	const uint32_t values[] = { 128, 4, kPagesWide, kPagesWide, kEntries, kEntries, kPhysicalPages, kClipLevels, kResolution, std::bit_cast<uint32_t>(256.0f), kSets, 1,
		kClipLevels, kClips, 64, 0 };
	std::copy(std::begin(values), std::end(values), constants.begin());
	const auto run = [&](ID3D12PipelineState* pipeline, uint32_t groups) {
		gpu.Run([&](ID3D12GraphicsCommandList& list) { Gpu::Dispatch(list, pipeline, constants, groups, 1, 1); });
	};
	const auto residentPages = [&] {
		return static_cast<size_t>(std::count_if(pageTable, pageTable + kEntries, [](uint32_t entry) { return (entry & TERRAIN_RVT_PAGE_VALID) != 0u; }));
	};
	const auto ownedPages = [&] {
		return static_cast<size_t>(std::count_if(owners, owners + kPhysicalPages, [](const auto& owner) { return owner[0] != 0xffffffffu; /* TERRAIN_RVT_PHYSICAL_PAGE_OWNER_FREE (terrainRvtCommon.hlsli) */ }));
	};

	// First use, then a resident page in every physical slot, as generation leaves them.
	uint32_t revision = 41;
	frame.contentRevision = revision;
	run(reset.Get(), kEntries / 64u);
	Require(info.flags == 0u, "the reset leaves the previous frame's info for all its threads to read");
	run(publish.Get(), 1);
	Require(info.flags == TERRAIN_RVT_INFO_INITIALIZED && info.contentRevision == revision && info.maxPhysicalPages == kPhysicalPages, "the info is published");
	Require(residentPages() == 0u && ownedPages() == 0u, "nothing is resident at first");
	const auto seed = [&] {
		uint32_t page = 0;
		for (uint32_t slot = 0; slot < kEntries && page < kPhysicalPages; slot += 7) {
			const auto& tag = tags[slot];
			if (tag.pageX == 0u && tag.pageY == 0u) {
				continue; // no page there (or the corner page, which looks the same)
			}
			pageTable[slot] = TERRAIN_RVT_PAGE_VALID | TERRAIN_RVT_PAGE_CONTENT_MASK | page;
			owners[page] = { slot, 0u, TERRAIN_RVT_PHYSICAL_PAGE_RESIDENT, 0u };
			++page;
		}
		counters[TERRAIN_RVT_COUNTER_ALLOCATED_PHYSICAL_PAGE_COUNT] = page;
		Require(page == kPhysicalPages, "the table has room for the test's pages");
	};
	seed();

	run(reset.Get(), kEntries / 64u);
	run(publish.Get(), 1);
	Require(residentPages() == kPhysicalPages && ownedPages() == kPhysicalPages, "the same content keeps every page");
	Require(counters[TERRAIN_RVT_COUNTER_ALLOCATED_PHYSICAL_PAGE_COUNT] == kPhysicalPages, "the same content keeps the allocation count");

	// Content changes, several times: a thread that saw the new info would keep its page.
	for (uint32_t repeat = 0; repeat < 8; ++repeat) {
		if (repeat != 0u) {
			seed();
		}
		frame.contentRevision = revision + 1u;
		run(reset.Get(), kEntries / 64u);
		std::printf("terrain-reset: change %u: %zu table entries and %zu owners left\n", repeat, residentPages(), ownedPages());
		Require(info.contentRevision == revision, "the reset leaves the previous frame's info for all its threads to read");
		Require(residentPages() == 0u && ownedPages() == 0u, "a content change drops every page");
		Require(counters[TERRAIN_RVT_COUNTER_ALLOCATED_PHYSICAL_PAGE_COUNT] == 0u, "a content change resets the allocation count");
		run(publish.Get(), 1);
		Require(info.contentRevision == ++revision, "the new content's info is published");
	}
}

// ---- The terrain's dielectric F0: a layer's specular level times its RMAOS alpha.

// terrain_dielectric_test.hlsl's order. The layers' RMAOS textures start at kRmaosSlot.
enum DielectricSlot : uint32_t { DSets, DFrame, DLayers, DLayerRefs, DRegions, DStochasticLayers, DWeightBlocks, DResults, DBlocks, DAtlas };
constexpr uint32_t kRmaosSlot = 16;

struct DielectricResult {
	float albedo, metallic, dielectricF0, layerF0;
	std::array<uint32_t, 4> constantBlock;
	float pageMin, pageMax;
};

ComPtr<ID3D12Resource> SampledTexture(Gpu& gpu, uint32_t slot, uint32_t width, uint32_t height, DXGI_FORMAT format, ID3D12Resource* source, uint32_t rowPitch) {
	D3D12_HEAP_PROPERTIES defaultHeap{};
	defaultHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
	D3D12_RESOURCE_DESC desc{};
	desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	desc.Width = width;
	desc.Height = height;
	desc.DepthOrArraySize = 1;
	desc.MipLevels = 1;
	desc.Format = format;
	desc.SampleDesc.Count = 1;
	ComPtr<ID3D12Resource> texture;
	Check(gpu.device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&texture)), "texture");
	gpu.Run([&](ID3D12GraphicsCommandList& list) {
		D3D12_TEXTURE_COPY_LOCATION to{}, from{};
		to.pResource = texture.Get();
		to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
		from.pResource = source;
		from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
		from.PlacedFootprint.Footprint = { format, width, height, 1, rowPitch };
		list.CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
		const D3D12_RESOURCE_BARRIER barrier = Gpu::Transition(texture.Get(), 0, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
		list.ResourceBarrier(1, &barrier);
	});
	gpu.device->CreateShaderResourceView(texture.Get(), nullptr, gpu.Slot(slot));
	return texture;
}

void TestTerrainDielectric(Gpu& gpu) {
	using namespace org::terrain::gpu;
	const auto compile = [&](const wchar_t* decode) {
		return gpu.Pipeline(slab_gpu_test::CompileComputeShader(TERRAIN_DIELECTRIC_TEST_SHADER, std::vector<std::wstring>{ TERRAIN_HOST_STUB_DIR, GPU_TEST_INCLUDE_DIR, MODULE_ABI_INCLUDE_DIR },
			{ std::wstring(L"TERRAIN_DIELECTRIC_DECODE=") + decode }, nullptr, L"cs_6_6"));
	};
	const auto evaluate = compile(L"0");
	const auto decode = compile(L"1");

	// Every layer's base colour is kAlbedo, so the blend's F0 is the mean of the layers' own. rmaos -1: the layer has no texture.
	constexpr float kAlbedo = 0.5f;
	constexpr std::array<std::array<float, 4>, 3> kRmaos = { { { 0.5f, 0.0f, 1.0f, 1.0f }, { 0.5f, 0.0f, 1.0f, 0.5f }, { 0.5f, 1.0f, 1.0f, 0.5f } } };
	struct Layer {
		bool pbr;
		float level;
		int rmaos;
	};
	const std::vector<Layer> layers = {
		{ false, 0.08f, 0 },  // 0: not PBR: its level and texture are not read
		{ true, 0.04f, 0 },   // 1: what a PBR layer is by default
		{ true, 0.08f, 1 },   // 2: 0.08 * 0.5: the default again
		{ true, 0.2f, 1 },    // 3: 0.1
		{ true, 0.08f, 0 },   // 4: 0.08
		{ true, 0.5f, 0 },    // 5: over the largest a page holds
		{ true, 0.12f, 2 },   // 6: a metal: its level shows nowhere
		{ true, 0.08f, -1 },  // 7: PBR without its texture: the default
		{ true, 0.0f, 0 },    // 8: no reflectance
	};
	struct Region {
		std::vector<uint32_t> layers;
		std::vector<uint32_t> weights; // of 255
		bool isDefault;
	};
	const std::vector<Region> regions = {
		{ { 0 }, { 255 }, true }, { { 1 }, { 255 }, true }, { { 0, 1, 7 }, { 90, 100, 65 }, true }, { { 2 }, { 255 }, true }, { { 6 }, { 255 }, true },
		{ { 3 }, { 255 }, false }, { { 4 }, { 255 }, false }, { { 5 }, { 255 }, false }, { { 8 }, { 255 }, false }, { { 0, 3 }, { 100, 155 }, false },
		{ { 3, 6 }, { 128, 127 }, false }, { { 4, 6, 1 }, { 120, 60, 75 }, false },
	};
	constexpr uint32_t kCases = 256; // a multiple of the kernel's 64 threads

	std::vector<ComPtr<ID3D12Resource>> kept;
	const auto shared = [&](size_t bytes) {
		uint8_t* mapped = nullptr;
		kept.push_back(SharedBuffer(gpu.device, bytes, mapped));
		return mapped;
	};
	const auto rows = [&](uint32_t slot, const auto& data) {
		using Row = std::remove_cvref_t<decltype(data[0])>;
		std::memcpy(shared(data.size() * sizeof(Row)), data.data(), data.size() * sizeof(Row));
		D3D12_SHADER_RESOURCE_VIEW_DESC view{};
		view.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
		view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		view.Buffer.NumElements = static_cast<UINT>(data.size());
		view.Buffer.StructureByteStride = sizeof(Row);
		gpu.device->CreateShaderResourceView(kept.back().Get(), &view, gpu.Slot(slot));
	};
	const auto written = [&](uint32_t slot, uint32_t stride) {
		uint8_t* const mapped = shared(size_t{ kCases } * stride);
		D3D12_UNORDERED_ACCESS_VIEW_DESC view{};
		view.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
		view.Buffer.NumElements = kCases;
		view.Buffer.StructureByteStride = stride;
		gpu.device->CreateUnorderedAccessView(kept.back().Get(), nullptr, &view, gpu.Slot(slot));
		return mapped;
	};

	std::vector<TerrainLayerInfo> layerRows;
	for (const Layer& l : layers) {
		TerrainLayerInfo row{};
		row.diffuseTextureIndex = row.normalTextureIndex = row.heightTextureIndex = row.rmaosTextureIndex = TERRAIN_INVALID_DESCRIPTOR;
		row.diffuseSamplerIndex = row.normalSamplerIndex = row.heightSamplerIndex = row.rmaosSamplerIndex = TERRAIN_INVALID_DESCRIPTOR;
		row.stochasticLayerIndex = TERRAIN_INVALID_DESCRIPTOR;
		if (l.rmaos >= 0) {
			row.rmaosTextureIndex = kRmaosSlot + static_cast<uint32_t>(l.rmaos);
			row.rmaosSamplerIndex = 0;
		}
		row.normalChannels = { 0u, 1u, 2u };
		row.flags = l.pbr ? TERRAIN_LAYER_FLAG_PBR : 0u;
		row.fallbackColor = { kAlbedo, kAlbedo, kAlbedo, 1.0f };
		row.uvScale = row.heightScale = row.roughnessScale = 1.0f;
		row.specularLevel = l.level;
		layerRows.push_back(row);
	}
	std::vector<TerrainLayerRefInfo> references;
	std::vector<TerrainRegionInfo> regionRows;
	std::vector<uint32_t> weightBlocks; // a region's lattice is 2 x 2 samples a layer, one word, all the same
	for (uint32_t i = 0; i < regions.size(); ++i) {
		TerrainRegionInfo row{};
		row.regionX = static_cast<int32_t>(i);
		row.layerRefStart = static_cast<uint32_t>(references.size());
		row.layerRefCount = static_cast<uint32_t>(regions[i].layers.size());
		row.weightBlockStart = static_cast<uint32_t>(weightBlocks.size() * 4u);
		row.weightSampleSide = 2;
		row.weightSamplesPerLayer = 4;
		regionRows.push_back(row);
		for (size_t l = 0; l < regions[i].layers.size(); ++l) {
			references.push_back({ regions[i].layers[l], 0u, 0u, 0u });
			weightBlocks.push_back(regions[i].weights[l] * 0x01010101u);
		}
	}
	TerrainSetInfo set{};
	set.regionCountX = set.regionCount = static_cast<uint32_t>(regions.size());
	set.regionCountY = 1;
	set.layerCount = static_cast<uint32_t>(layers.size());
	set.layerRefCount = static_cast<uint32_t>(references.size());
	set.weightBlockCount = static_cast<uint32_t>(weightBlocks.size() * 4u);
	set.regionSizeWorld = 64.0f;

	rows(DSets, std::vector<TerrainSetInfo>{ set });
	rows(DLayers, layerRows);
	rows(DLayerRefs, references);
	rows(DRegions, regionRows);
	rows(DStochasticLayers, std::vector<TerrainStochasticLayerInfo>(1));
	rows(DWeightBlocks, weightBlocks);
	static_assert(sizeof(TerrainFrameConstants) <= 256);
	shared(256); // the frame, all zero: no RVT, parallax or stochastic tiling
	const D3D12_CONSTANT_BUFFER_VIEW_DESC frameView{ kept.back()->GetGPUVirtualAddress(), 256 };
	gpu.device->CreateConstantBufferView(&frameView, gpu.Slot(DFrame));
	const auto* results = reinterpret_cast<const DielectricResult*>(written(DResults, sizeof(DielectricResult)));
	const auto* blocks = reinterpret_cast<const std::array<uint32_t, 4>*>(written(DBlocks, 16));
	ID3D12Resource* const blockBuffer = kept.back().Get();
	for (uint32_t i = 0; i < kRmaos.size(); ++i) {
		std::memcpy(shared(256), kRmaos[i].data(), sizeof(kRmaos[i]));
		ID3D12Resource* const source = kept.back().Get();
		kept.push_back(SampledTexture(gpu, kRmaosSlot + i, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, source, 256));
	}

	gpu.Run([&](ID3D12GraphicsCommandList& list) { Gpu::Dispatch(list, evaluate.Get(), {}, kCases / 64u, 1, 1); });
	kept.push_back(SampledTexture(gpu, DAtlas, kCases * 4u, 4, DXGI_FORMAT_BC7_UNORM, blockBuffer, kCases * 16u));
	gpu.Run([&](ID3D12GraphicsCommandList& list) { Gpu::Dispatch(list, decode.Get(), {}, kCases / 64u, 1, 1); });

	constexpr float kDefault = 0.04f, kLargest = 0.2f;
	constexpr float kPageTolerance = 1.6f * kLargest / 255.0f; // half a step of rounding and one of the block's shared low bit
	uint32_t failures = 0;
	const auto expect = [&](bool condition, uint32_t index, const char* what, float actual, float expected) {
		if (!condition && ++failures <= 16u) {
			std::printf("terrain-dielectric: case %u (region %zu): %s: %.7f, expected %.7f\n", index, index % regions.size(), what, actual, expected);
		}
	};
	for (uint32_t i = 0; i < kCases; ++i) {
		const Region& region = regions[i % regions.size()];
		const DielectricResult& r = results[i];
		// Community Shaders' F0 of each layer, lerp(alpha * level, albedo, metallic), blended by weight.
		float f0 = 0.0f, weights = 0.0f;
		for (size_t l = 0; l < region.layers.size(); ++l) {
			const Layer& layer = layers[region.layers[l]];
			const bool textured = layer.pbr && layer.rmaos >= 0;
			const float level = textured ? std::min(kRmaos[layer.rmaos][3] * layer.level, kLargest) : kDefault;
			const float metallic = textured ? kRmaos[layer.rmaos][1] : 0.0f;
			const float weight = static_cast<float>(region.weights[l]);
			f0 += weight * (level + (kAlbedo - level) * metallic);
			weights += weight;
		}
		f0 /= weights;
		const auto blended = [&](float dielectric) { return dielectric + (r.albedo - dielectric) * r.metallic; };
		expect(std::abs(blended(r.dielectricF0) - f0) <= 1.0e-5f, i, "the direct evaluation's F0", blended(r.dielectricF0), f0);
		expect(std::abs(r.layerF0 - f0) <= 1.0e-5f, i, "the layer samples' F0", r.layerF0, f0);
		expect(std::abs(blended(r.pageMin) - f0) <= kPageTolerance && std::abs(blended(r.pageMax) - f0) <= kPageTolerance, i, "the page's F0", blended(r.pageMin), f0);
		if (region.isDefault) {
			expect(r.dielectricF0 == kDefault, i, "a default blend is exactly the default", r.dielectricF0, kDefault);
			expect(r.pageMin == kDefault && r.pageMax == kDefault, i, "and so is its page", r.pageMin, kDefault);
			// The block with 0.04 in its alpha is the block of a constant 255 but for the alpha endpoints, bits 49 to 62.
			constexpr uint32_t kAlphaBits = 0x3fffu << 17;
			const auto &a = blocks[i], &b = r.constantBlock;
			expect(a[0] == b[0] && ((a[1] ^ b[1]) & ~kAlphaBits) == 0u && a[2] == b[2] && a[3] == b[3], i, "its colour block is unchanged", 0.0f, 0.0f);
		}
	}
	std::printf("terrain-dielectric: %u cases over %zu regions, %u failures\n", kCases, regions.size(), failures);
	Require(failures == 0u, "the terrain's dielectric F0");
}

} // namespace

int main(int argc, char** argv) {
	try {
		const std::string only = argc > 1 ? argv[1] : "";
		Require(only.empty() || only == "depth-pyramid" || only == "terrain-reset" || only == "terrain-dielectric", "unknown test " + only);
		Gpu gpu;
		if (only.empty() || only == "depth-pyramid") {
			TestDepthPyramid(gpu);
		}
		if (only.empty() || only == "terrain-reset") {
			TestTerrainReset(gpu);
		}
		if (only.empty() || only == "terrain-dielectric") {
			TestTerrainDielectric(gpu);
		}
	} catch (const std::exception& e) {
		std::fprintf(stderr, "FAILED: %s\n", e.what());
		return 1;
	}
	std::puts("OK");
	return 0;
}
