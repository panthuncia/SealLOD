// Compute shaders of the rendering modules on the GPU (WARP with BR_GPU_TESTS_WARP=1), without a graph: the test makes the
// resources and records the dispatches the module's pass records. Runs from the renderer's runtime directory, over the staged
// shaders.
//   depth-pyramid   every mip against a CPU reduction, on both sides of one SPD dispatch's 4096 texels
//   terrain-reset   the RVT's frame reset: a content change drops every page, the same content keeps every page
// An argument names the one to run; none runs both.
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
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
		desc.Desc_1_1 = { 1, &constants, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED };
		ComPtr<ID3DBlob> blob, errors;
		Check(D3D12SerializeVersionedRootSignature(&desc, &blob, &errors), "root signature");
		Check(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)), "root");
		D3D12_DESCRIPTOR_HEAP_DESC heapDesc{ D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 64, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0 };
		Check(device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&heap)), "descriptor heap");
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
		ID3D12DescriptorHeap* heaps[] = { heap.Get() };
		list->SetDescriptorHeaps(1, heaps);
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
	ComPtr<ID3D12Fence> fence;
	uint64_t fenceValue = 0;
};

// ---- Depth pyramid.

struct PyramidCase {
	uint32_t width, height, slices = 1;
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

	const PyramidCase cases[] = {
		{ 1, 1 }, { 5, 3 }, { 64, 64 }, { 100, 700 }, { 1920, 1080 }, { 4096, 2048 }, { 4096, 4096 }, { 333, 4000, 3 }, // one dispatch
		{ 4097, 100 }, { 5120, 1440 }, { 90, 5000 }, { 5120, 2880 }, { 8192, 8192 }, { 16384, 65 }, { 4200, 1000, 2 },   // two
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
		auto counters = MakeBuffer(gpu.device, D3D12_HEAP_TYPE_DEFAULT, test.slices * 4u, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
			D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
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
			// As the module's Record does.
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
			if (wrong) {
				++failures;
				std::fprintf(stderr, "depth pyramid %ux%u (padded %ux%u) slice %u mip %u: %llu of %llu texels wrong, %llu unwritten\n", test.width, test.height, width,
					height, i / mipLevels, mip, static_cast<unsigned long long>(wrong), static_cast<unsigned long long>(uint64_t{ w } * h),
					static_cast<unsigned long long>(unwritten));
			}
		}
		readback->Unmap(0, nullptr);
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

} // namespace

int main(int argc, char** argv) {
	try {
		const std::string only = argc > 1 ? argv[1] : "";
		Require(only.empty() || only == "depth-pyramid" || only == "terrain-reset", "unknown test " + only);
		Gpu gpu;
		if (only.empty() || only == "depth-pyramid") {
			TestDepthPyramid(gpu);
		}
		if (only.empty() || only == "terrain-reset") {
			TestTerrainReset(gpu);
		}
	} catch (const std::exception& e) {
		std::fprintf(stderr, "FAILED: %s\n", e.what());
		return 1;
	}
	std::puts("OK");
	return 0;
}
