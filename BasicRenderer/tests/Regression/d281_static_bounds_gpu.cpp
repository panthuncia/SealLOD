// Many static placements that arrive or leave together invalidate the shadow map with a bounded number of merged spheres
// (MergeShadowBounds): every page under any of the placements must go, in the sun's clips and in the faces of local lights, and pages
// away from them must stay.
//
// The production entry VsmInvalidateBoundsCSMain runs on the GPU (WARP with BR_GPU_TESTS_WARP=1) from the staged shaders, through
// d281_static_bounds_test.hlsl. Harness as in Plugins/VirtualShadows/tests/Regression/vsm7_invalidate_wrap_seam_gpu.cpp; runs from the
// renderer's runtime directory. The expected pages are those under the placements' centres, projected here.
// Returns 0 pass, 1 bug, 2 broken control or setup.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <span>
#include <string>
#include <vector>

#include "SlabGpuHarness.h"

#include <DirectXMath.h>

#include <ORGVirtualShadowMaps/VsmLayout.h>

#include "Scene/Objects/StaticShadowBounds.h"

namespace {

using DirectX::XMFLOAT4;
using slab_gpu_test::Check;
using slab_gpu_test::ComPtr;

constexpr uint32_t kRootConstants = 48; // MiscUintRootConstants (orgModuleAbi.hlsli)
using Constants = std::array<uint32_t, kRootConstants>;

// Vsm::Slot in d281_static_bounds_test.hlsl.
enum Slot : uint32_t { Frame, ClipmapInfo, SliceCameras, Bounds, DirtyFlags, Metadata, Stats, PageTable, SlotCount };

constexpr uint32_t kTable = org::vsm::VsmMaxPageTableResolution;
constexpr uint32_t kPages = kTable * kTable;
constexpr uint32_t kSlices = 1u + org::vsm::VsmLocalSlicesPerFace; // the clip's, then the local face's
constexpr uint32_t kMaxBounds = 256;                               // BrCLodInstanceChanges::kMaxStaticSpheres

// VsmBoundsInvalidationInput in vsmPageManagement.hlsli.
struct BoundsInput {
	float centerRadius[4];
	uint32_t clipmapMask, providerLabel, mobility, pad;
};
static_assert(sizeof(BoundsInput) == 32);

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

		static_assert(sizeof(org::vsm::VsmFrameInfo) <= 768);
		Make(Frame, 768);
		const D3D12_CONSTANT_BUFFER_VIEW_DESC view{ buffers[Frame]->GetGPUVirtualAddress(), 768 };
		device->CreateConstantBufferView(&view, Handle(Frame));
		Structured(ClipmapInfo, org::vsm::VsmMaxSliceCount, sizeof(org::vsm::VsmClipmapInfo), false);
		Structured(SliceCameras, org::vsm::VsmMaxSliceCount, sizeof(org::vsm::VsmSliceCamera), false);
		Structured(Bounds, kMaxBounds, sizeof(BoundsInput), false);
		Structured(DirtyFlags, kSlices * kPages, sizeof(uint32_t), true);
		Structured(Metadata, kSlices * kPages, sizeof(org::vsm::VsmPhysicalPageInfo), true);
		Structured(Stats, 1, sizeof(org::vsm::VsmStats), true);

		D3D12_HEAP_PROPERTIES properties{};
		properties.Type = D3D12_HEAP_TYPE_DEFAULT;
		D3D12_RESOURCE_DESC table{};
		table.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
		table.Width = kTable;
		table.Height = kTable;
		table.DepthOrArraySize = static_cast<UINT16>(org::vsm::VsmMaxSliceCount);
		table.MipLevels = 1;
		table.Format = DXGI_FORMAT_R32_UINT;
		table.SampleDesc.Count = 1;
		table.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
		Check(device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &table, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
				  IID_PPV_ARGS(&buffers[PageTable])),
			"page table");
		D3D12_UNORDERED_ACCESS_VIEW_DESC tableView{};
		tableView.Format = DXGI_FORMAT_R32_UINT;
		tableView.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
		tableView.Texture2DArray.ArraySize = org::vsm::VsmMaxSliceCount;
		device->CreateUnorderedAccessView(buffers[PageTable].Get(), nullptr, &tableView, Handle(PageTable));
	}

	template <class T>
	T* Memory(Slot slot) const { return reinterpret_cast<T*>(memory[slot]); }

	// Compiles `entry` of the test's shader and dispatches it.
	void Run(const wchar_t* entry, const Constants& constants, uint32_t groupsX, uint32_t groupsY, uint32_t groupsZ) {
		const std::vector<uint8_t> shader = slab_gpu_test::CompileComputeShader(VSM_TEST_SHADER,
			std::vector<std::wstring>{ VSM_TEST_STUB_DIR, GPU_TEST_INCLUDE_DIR, MODULE_ABI_INCLUDE_DIR },
			std::vector<std::wstring>{ std::wstring(entry) + L"=CSMain" }, nullptr, L"cs_6_6");
		D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
		desc.pRootSignature = root.Get();
		desc.CS = { shader.data(), shader.size() };
		ComPtr<ID3D12PipelineState> pipeline;
		Check(device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&pipeline)), "pipeline");
		ComPtr<ID3D12CommandAllocator> allocator;
		Check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COMPUTE, IID_PPV_ARGS(&allocator)), "allocator");
		ComPtr<ID3D12GraphicsCommandList> list;
		Check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COMPUTE, allocator.Get(), pipeline.Get(), IID_PPV_ARGS(&list)), "list");
		ID3D12DescriptorHeap* heaps[] = { heap.Get() };
		list->SetDescriptorHeaps(1, heaps);
		list->SetComputeRootSignature(root.Get());
		list->SetComputeRoot32BitConstants(0, kRootConstants, constants.data(), 0);
		list->Dispatch(groupsX, groupsY, groupsZ);
		Check(list->Close(), "close");
		ID3D12CommandQueue* const queue = slab_gpu_test::TestQueue(device);
		ID3D12CommandList* lists[] = { list.Get() };
		queue->ExecuteCommandLists(1, lists);
		Check(queue->Signal(fence.Get(), ++fenceValue), "signal");
		HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
		Check(fence->SetEventOnCompletion(fenceValue, event), "event");
		if (WaitForSingleObject(event, 25000) != WAIT_OBJECT_0) {
			std::fputs("GPU work did not finish within 25 s\n", stderr);
			std::fflush(stderr);
			std::_Exit(2);
		}
		CloseHandle(event);
		Check(device->GetDeviceRemovedReason(), "device removed");
	}

	bool isWarp = false;

private:
	D3D12_CPU_DESCRIPTOR_HANDLE Handle(uint32_t index) const {
		D3D12_CPU_DESCRIPTOR_HANDLE handle = heap->GetCPUDescriptorHandleForHeapStart();
		handle.ptr += size_t{ index } * device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
		return handle;
	}

	// A zeroed buffer the CPU and the GPU both write.
	void Make(Slot slot, size_t bytes) {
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
		Check(device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&buffers[slot])),
			"shared buffer");
		void* mapped = nullptr;
		Check(buffers[slot]->Map(0, nullptr, &mapped), "map shared buffer");
		std::memset(mapped, 0, bytes);
		memory[slot] = static_cast<uint8_t*>(mapped);
	}

	void Structured(Slot slot, uint32_t count, uint32_t stride, bool unorderedAccess) {
		Make(slot, size_t{ count } * stride);
		if (unorderedAccess) {
			D3D12_UNORDERED_ACCESS_VIEW_DESC view{};
			view.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
			view.Buffer.NumElements = count;
			view.Buffer.StructureByteStride = stride;
			device->CreateUnorderedAccessView(buffers[slot].Get(), nullptr, &view, Handle(slot));
			return;
		}
		D3D12_SHADER_RESOURCE_VIEW_DESC view{};
		view.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
		view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		view.Buffer.NumElements = count;
		view.Buffer.StructureByteStride = stride;
		device->CreateShaderResourceView(buffers[slot].Get(), &view, Handle(slot));
	}

	ID3D12Device* device = nullptr;
	ComPtr<ID3D12RootSignature> root;
	ComPtr<ID3D12DescriptorHeap> heap;
	ComPtr<ID3D12Fence> fence;
	uint64_t fenceValue = 0;
	std::array<ComPtr<ID3D12Resource>, SlotCount> buffers;
	std::array<uint8_t*, SlotCount> memory{};
};

// The clip is orthographic with the placements' own xy as its ndc. The light is a unit behind the clip's origin and looks along z with
// a field of view of 90 degrees.
constexpr float kLightZ = -1.0f;

uint32_t PageOf(float ndcX, float ndcY) {
	const auto page = [](float uv) { return (std::min)(static_cast<uint32_t>(uv * kTable), kTable - 1u); };
	return page(0.5f - ndcY * 0.5f) * kTable + page(ndcX * 0.5f + 0.5f);
}

// The page under a point in the clip's slice, and in the finest mip of the face's.
uint32_t SunPage(float x, float y) { return PageOf(x, y); }
uint32_t LocalPage(float x, float y, float z) { return kPages + PageOf(x / (z - kLightZ), y / (z - kLightZ)); }

struct Result {
	uint32_t missedSun = 0, missedLocal = 0; // placements whose page stayed
	uint32_t freedSun = 0, freedLocal = 0;   // pages freed in the clip, and in the face's finest mip
	bool farFreed = false;                   // a page far from every placement went
};

Result Invalidate(Gpu& gpu, std::span<const XMFLOAT4> placements, std::span<const XMFLOAT4> bounds) {
	auto* const cameras = gpu.Memory<org::vsm::VsmSliceCamera>(SliceCameras);
	cameras[0].viewProjection = DirectX::XMMatrixIdentity();
	cameras[0].isOrtho = 1;
	auto& camera = cameras[org::vsm::VsmFirstLocalSlice];
	camera.view = DirectX::XMMatrixTranslation(0.0f, 0.0f, -kLightZ);
	camera.projection = DirectX::XMMatrixPerspectiveFovLH(DirectX::XM_PIDIV2, 1.0f, 0.05f, 10.0f);
	camera.viewProjection = camera.view * camera.projection;
	auto* const infos = gpu.Memory<org::vsm::VsmClipmapInfo>(ClipmapInfo);
	infos[0] = org::vsm::VsmClipmapInfo{};
	infos[0].flags = org::vsm::VsmClipmapValidFlag;
	auto& face = infos[org::vsm::VsmFirstLocalSlice];
	face = org::vsm::VsmClipmapInfo{};
	face.worldOriginZ = kLightZ;
	face.pageTableLayer = org::vsm::VsmFirstLocalSlice;
	face.flags = org::vsm::VsmClipmapValidFlag | org::vsm::VsmClipmapLocalFlag;
	face.depthNear = 0.05f;
	face.depthRange = 9.95f;

	auto* const inputs = gpu.Memory<BoundsInput>(Bounds);
	for (std::size_t i = 0; i < bounds.size(); ++i)
		inputs[i] = { { bounds[i].x, bounds[i].y, bounds[i].z, bounds[i].w }, 0xFFFFFFFFu, 0u, 0u, 0u };
	auto* const pages = gpu.Memory<org::vsm::VsmPhysicalPageInfo>(Metadata);
	for (uint32_t page = 0; page < kSlices * kPages; ++page) {
		pages[page] = org::vsm::VsmPhysicalPageInfo{};
		pages[page].meta.ownerVirtualAddress = page % kPages;
		pages[page].meta.ownerClipmapIndex = page < kPages ? 0u : org::vsm::VsmFirstLocalSlice + page / kPages - 1u;
		pages[page].meta.flags = org::vsm::VsmPhysicalPageResidentFlag;
	}
	gpu.Run(L"TestFillPageTableCSMain", Constants{}, kTable / 8u, kTable / 8u, kSlices);

	// ORGVirtualShadowMaps/RootConstants/vsmInvalidateRootConstants.h.
	Constants constants{};
	constants[2] = ClipmapInfo;
	constants[3] = PageTable;
	constants[4] = DirtyFlags;
	constants[5] = Metadata;
	constants[6] = 1; // clips
	constants[7] = kTable;
	constants[9] = Stats;
	constants[10] = Bounds;
	constants[11] = static_cast<uint32_t>(bounds.size());
	constants[13] = 1; // local faces
	gpu.Run(L"VsmInvalidateBoundsCSMain", constants, (static_cast<uint32_t>(bounds.size()) + 63u) / 64u, 1u, 1u);

	const auto freed = [&](uint32_t page) { return (pages[page].meta.flags & org::vsm::VsmPhysicalPageResidentFlag) == 0u; };
	Result result;
	for (const XMFLOAT4& placement : placements) {
		result.missedSun += freed(SunPage(placement.x, placement.y)) ? 0u : 1u;
		result.missedLocal += freed(LocalPage(placement.x, placement.y, placement.z)) ? 0u : 1u;
	}
	for (uint32_t page = 0; page < kPages; ++page) {
		result.freedSun += freed(page) ? 1u : 0u;
		result.freedLocal += freed(kPages + page) ? 1u : 0u;
	}
	result.farFreed = freed(SunPage(0.5f, -0.5f)) || freed(LocalPage(0.5f, -0.5f, 0.5f));
	return result;
}

// Two groups of placements in opposite quadrants of the clip, each 0.3 wide.
std::vector<XMFLOAT4> Placements() {
	std::vector<XMFLOAT4> placements;
	uint32_t state = 12345u;
	const auto random = [&] { // in [-0.15, 0.15)
		state = state * 1664525u + 1013904223u;
		return (static_cast<float>(state >> 8u) / 16777216.0f - 0.5f) * 0.3f;
	};
	for (uint32_t i = 0; i < 6000u; ++i) {
		const float center = i % 2u == 0u ? -0.5f : 0.5f;
		const float x = center + random(), y = center + random(), z = 0.5f + random() * 0.1f;
		placements.push_back({ x, y, z, 0.004f });
	}
	return placements;
}

} // namespace

int main() {
	try {
		Gpu gpu;
		std::printf("device: %s\n", gpu.isWarp ? "WARP" : "hardware");
		const std::vector<XMFLOAT4> placements = Placements();

		const std::vector<XMFLOAT4> few(placements.begin(), placements.begin() + kMaxBounds);
		const Result own = Invalidate(gpu, few, few);
		if (own.missedSun != 0u || own.missedLocal != 0u || own.farFreed) {
			std::printf("CONTROL failed: %u placements with bounds of their own: %u sun pages and %u local pages under them stayed, far pages %s\n", kMaxBounds,
				own.missedSun, own.missedLocal, own.farFreed ? "went" : "stayed");
			return 2;
		}
		const Result cut = Invalidate(gpu, placements, few);
		if (cut.missedSun == 0u || cut.missedLocal == 0u) {
			std::puts("CONTROL failed: the bounds of the first placements alone cover all of them, so the test cannot see a lost one");
			return 2;
		}
		std::puts("CONTROL ok: a placement's own bounds free its pages, and leaving placements out leaves pages");

		std::vector<XMFLOAT4> merged = placements;
		br::render::MergeShadowBounds(merged, kMaxBounds);
		if (merged.size() > kMaxBounds) {
			std::printf("BUG: expected at most %u merged bounds, got %zu\n", kMaxBounds, merged.size());
			return 1;
		}
		const Result all = Invalidate(gpu, placements, merged);
		std::printf("%zu placements, %zu bounds: %u of %u sun pages and %u local pages freed\n", placements.size(), merged.size(), all.freedSun, kPages,
			all.freedLocal);
		if (all.missedSun != 0u || all.missedLocal != 0u) {
			std::printf("BUG: expected the pages under every placement freed; %u placements kept their sun page and %u their local page\n", all.missedSun,
				all.missedLocal);
			return 1;
		}
		if (all.farFreed || all.freedSun > kPages / 2u || all.freedLocal > kPages / 2u) {
			std::puts("BUG: expected the pages away from the placements to stay");
			return 1;
		}
		std::puts("PASS");
		return 0;
	} catch (const std::exception& e) {
		std::fprintf(stderr, "setup failed: %s\n", e.what());
		return 2;
	}
}
