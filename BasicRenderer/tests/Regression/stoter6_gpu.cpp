// Review 2026-12-26, round 6, area stoter: production HLSL of the stochastic lighting module and the terrain RVT behind small kernels
// (WARP with BR_GPU_TESTS_WARP=1). One group a finding:
//   window    stoter-F2: a height page is found only inside its clip's window;
//   mipoffset stoter-F3: a mip offset of -0.06 moves 6% of the footprints one level finer, not all of them;
//   sequence  stoter-F5: two dimensions of one pixel's sequence are independent over the frames.
// Exit codes: 0 pass, 1 bug, 2 broken control or setup.
#include "pshader_support.h"

#include <ORGTerrainRVT/TerrainGpuTypes.h>

#include <array>

using namespace pshader;
using slab_gpu_test::Check;
using slab_gpu_test::ComPtr;

namespace {

	std::vector<uint8_t> CompileRvt(const std::vector<std::wstring>& defines) {
		const std::vector<std::wstring> includes = { PSHADER_TEST_DIR, PSHADER_DATA_DIR, TERRAIN_HOST_STUB_DIR, GPU_TEST_INCLUDE_DIR,
			MODULE_ABI_INCLUDE_DIR };
		return slab_gpu_test::CompileComputeShader(STOTER_RVT_SHADER, includes, defines, nullptr, L"cs_6_6");
	}

	// ---- stoter-F2 ----

	ComPtr<ID3D12Resource> Upload(ID3D12Device* device, const void* data, size_t bytes) {
		auto buffer = slab_gpu_test::MakeBuffer(device, D3D12_HEAP_TYPE_UPLOAD, bytes, D3D12_RESOURCE_STATE_GENERIC_READ);
		void* mapped = nullptr;
		Check(buffer->Map(0, nullptr, &mapped), "map upload");
		std::memcpy(mapped, data, bytes);
		buffer->Unmap(0, nullptr);
		return buffer;
	}

	// RunOnGpu with typed buffers, a texture and the linear clamp sampler: heap slot 0 the height resident cache, 1 the physical pages'
	// atlas places, 2 a height atlas of one texel.
	std::vector<Result> RunWindow(const std::vector<Case>& cases, const std::vector<org::terrain::gpu::TerrainRvtHeightResidentCacheEntry>& cache) {
		const std::vector<uint8_t> shader = CompileRvt({});
		bool warp = false;
		ID3D12Device* const device = slab_gpu_test::TestDevice(warp);

		std::array<D3D12_ROOT_PARAMETER1, 3> parameters{};
		parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
		parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
		parameters[0].Descriptor.Flags = parameters[1].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
		parameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
		parameters[2].Constants = { 0, 9, 1 }; // slab_gpu_test_count.hlsli
		D3D12_STATIC_SAMPLER_DESC sampler{}; // orgModuleAbi.hlsli's g_linearClamp
		sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
		sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
		sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
		sampler.MaxLOD = D3D12_FLOAT32_MAX;
		sampler.ShaderRegister = 1;
		sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
		D3D12_VERSIONED_ROOT_SIGNATURE_DESC rootDesc{};
		rootDesc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
		rootDesc.Desc_1_1 = { UINT(parameters.size()), parameters.data(), 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED };
		ComPtr<ID3DBlob> rootBlob, rootErrors;
		Check(D3D12SerializeVersionedRootSignature(&rootDesc, &rootBlob, &rootErrors), "root signature");
		ComPtr<ID3D12RootSignature> root;
		Check(device->CreateRootSignature(0, rootBlob->GetBufferPointer(), rootBlob->GetBufferSize(), IID_PPV_ARGS(&root)), "root");
		D3D12_COMPUTE_PIPELINE_STATE_DESC psoDesc{};
		psoDesc.pRootSignature = root.Get();
		psoDesc.CS = { shader.data(), shader.size() };
		ComPtr<ID3D12PipelineState> pso;
		Check(device->CreateComputePipelineState(&psoDesc, IID_PPV_ARGS(&pso)), "pipeline");

		constexpr UINT kSlots = 32; // every slot stoter6_rvt.hlsl names; the unused ones are null buffers
		D3D12_DESCRIPTOR_HEAP_DESC heapDesc{ D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kSlots, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0 };
		ComPtr<ID3D12DescriptorHeap> heap;
		Check(device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&heap)), "descriptor heap");
		const UINT increment = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
		const auto slot = [&](UINT index) {
			D3D12_CPU_DESCRIPTOR_HANDLE handle = heap->GetCPUDescriptorHandleForHeapStart();
			handle.ptr += SIZE_T(index) * increment;
			return handle;
		};
		const auto structured = [&](UINT index, ID3D12Resource* buffer, UINT count, UINT stride) {
			D3D12_SHADER_RESOURCE_VIEW_DESC view{};
			view.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
			view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
			view.Buffer.NumElements = count;
			view.Buffer.StructureByteStride = stride;
			device->CreateShaderResourceView(buffer, &view, slot(index));
		};
		for (UINT i = 0; i < kSlots; ++i) {
			structured(i, nullptr, 1, 16);
		}
		const auto cacheBuffer = Upload(device, cache.data(), cache.size() * sizeof(cache[0]));
		structured(0, cacheBuffer.Get(), UINT(cache.size()), sizeof(cache[0]));
		org::terrain::gpu::TerrainRvtPhysicalPageAtlasInfo place{};
		place.pageUvScale = { 1.0f, 1.0f };
		const auto placeBuffer = Upload(device, &place, sizeof(place));
		structured(1, placeBuffer.Get(), 1, sizeof(place));
		D3D12_HEAP_PROPERTIES defaultHeap{};
		defaultHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
		D3D12_RESOURCE_DESC atlasDesc{};
		atlasDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
		atlasDesc.Width = atlasDesc.Height = 1;
		atlasDesc.DepthOrArraySize = atlasDesc.MipLevels = 1;
		atlasDesc.Format = DXGI_FORMAT_R16_FLOAT;
		atlasDesc.SampleDesc.Count = 1;
		ComPtr<ID3D12Resource> atlas; // its texel is never judged
		Check(device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &atlasDesc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&atlas)),
			"height atlas");
		D3D12_SHADER_RESOURCE_VIEW_DESC atlasView{};
		atlasView.Format = DXGI_FORMAT_R16_FLOAT;
		atlasView.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
		atlasView.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		atlasView.Texture2DArray.MipLevels = 1;
		atlasView.Texture2DArray.ArraySize = 1;
		device->CreateShaderResourceView(atlas.Get(), &atlasView, slot(2));

		const auto input = Upload(device, cases.data(), cases.size() * sizeof(Case));
		const size_t outputBytes = cases.size() * sizeof(Result);
		const auto output = slab_gpu_test::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, outputBytes, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
			D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
		const auto readback = slab_gpu_test::MakeBuffer(device, D3D12_HEAP_TYPE_READBACK, outputBytes, D3D12_RESOURCE_STATE_COPY_DEST);

		ComPtr<ID3D12CommandAllocator> allocator;
		Check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COMPUTE, IID_PPV_ARGS(&allocator)), "allocator");
		ComPtr<ID3D12GraphicsCommandList> list;
		Check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COMPUTE, allocator.Get(), pso.Get(), IID_PPV_ARGS(&list)), "list");
		ID3D12DescriptorHeap* heaps[] = { heap.Get() };
		list->SetDescriptorHeaps(1, heaps);
		list->SetComputeRootSignature(root.Get());
		list->SetComputeRootShaderResourceView(0, input->GetGPUVirtualAddress());
		list->SetComputeRootUnorderedAccessView(1, output->GetGPUVirtualAddress());
		list->SetComputeRoot32BitConstant(2, UINT(cases.size() * sizeof(Case)), 0);
		list->Dispatch(UINT((cases.size() + 63) / 64), 1, 1);
		D3D12_RESOURCE_BARRIER barrier{};
		barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
		barrier.Transition = { output.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
			D3D12_RESOURCE_STATE_COPY_SOURCE };
		list->ResourceBarrier(1, &barrier);
		list->CopyBufferRegion(readback.Get(), 0, output.Get(), 0, outputBytes);
		Check(list->Close(), "close");
		ID3D12CommandQueue* const queue = slab_gpu_test::TestQueue(device);
		ID3D12CommandList* lists[] = { list.Get() };
		queue->ExecuteCommandLists(1, lists);
		ComPtr<ID3D12Fence> fence;
		Check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "fence");
		Check(queue->Signal(fence.Get(), 1), "signal");
		Check(fence->SetEventOnCompletion(1, nullptr), "wait"); // no event: returns when the fence has passed

		std::vector<Result> results(cases.size());
		void* mapped = nullptr;
		Check(readback->Map(0, nullptr, &mapped), "map readback");
		std::memcpy(results.data(), mapped, outputBytes);
		const D3D12_RANGE none{ 0, 0 };
		readback->Unmap(0, &none);
		return results;
	}

	// The table is a 4 x 4 window of the clip's pages at page (4, 4) of a 16 x 16 page terrain, every page of it resident but (6, 6).
	// Expected: the bounds TerrainRvtTryComputePageInClipInfoLocal applies for the material: a page outside the window or the terrain
	// has no entry, so the lookup misses and the caller evaluates the point directly.
	void Window(Report& report) {
		std::vector<org::terrain::gpu::TerrainRvtHeightResidentCacheEntry> cache(16);
		for (uint32_t y = 4; y < 8; ++y) {
			for (uint32_t x = 4; x < 8; ++x) {
				const uint32_t index = (y % 4) * 4 + x % 4;
				auto& entry = cache[index];
				entry.status = x == 6 && y == 6 ? 0u : 1u; // TERRAIN_RVT_HEIGHT_RESIDENT_CACHE_MISSING, _DIRECT
				entry.requestedPageX = entry.residentPageX = x;
				entry.requestedPageY = entry.residentPageY = y;
				entry.residentPageTableIndex = index;
			}
		}
		struct Setup {
			const char* name;
			std::array<std::array<float, 2>, 3> points;
			std::array<uint32_t, 3> hits;
		};
		const std::array<Setup, 6> setups = { {
			{ "one resident page", { { { 5.2f, 5.2f }, { 5.7f, 5.2f }, { 5.2f, 5.7f } } }, { 1, 1, 1 } },
			{ "a page not resident", { { { 6.2f, 6.2f }, { 6.7f, 6.2f }, { 6.2f, 6.7f } } }, { 0, 0, 0 } },
			{ "two pages of the window", { { { 5.2f, 5.2f }, { 6.2f, 6.2f }, { 7.2f, 5.2f } } }, { 1, 0, 1 } },
			{ "a page past the window", { { { 9.2f, 5.2f }, { 9.7f, 5.2f }, { 9.2f, 5.7f } } }, { 0, 0, 0 } },
			{ "a page before the window", { { { 1.2f, 1.2f }, { 1.7f, 1.2f }, { 1.2f, 1.7f } } }, { 0, 0, 0 } },
			{ "a patch over the window's edge", { { { 7.5f, 5.5f }, { 8.5f, 5.5f }, { 7.5f, 5.2f } } }, { 1, 0, 1 } },
		} };
		std::vector<Case> cases;
		for (const Setup& setup : setups) {
			Case c;
			Set(c.a, setup.points[0][0], setup.points[0][1], setup.points[1][0], setup.points[1][1]);
			Set(c.b, setup.points[2][0], setup.points[2][1]);
			cases.push_back(c);
		}
		const std::vector<Result> results = RunWindow(cases, cache);
		for (size_t i = 0; i < setups.size(); ++i) {
			const Result& r = results[i];
			const auto& hits = setups[i].hits;
			const bool ok = r.U(0) == hits[0] && r.U(1) == hits[1] && r.U(2) == hits[2];
			if (i < 3) {
				report.Control(r.U(3) == 1 && ok, "%s: hits %u %u %u", setups[i].name, r.U(0), r.U(1), r.U(2));
				if (i == 2) {
					report.ControlOk();
				}
			} else if (!ok) {
				report.Bug("stoter-F2", "%s: expected hits %u %u %u, got %u %u %u (another page's height)", setups[i].name, hits[0], hits[1], hits[2],
					r.U(0), r.U(1), r.U(2));
			}
		}
	}

	// ---- stoter-F3 ----

	// Footprints even in log2 over whole levels, away from both ends of the clips: the mean level is the mean of floor(x + offset), which
	// is the mean without an offset plus the offset.
	void MipOffset(Report& report) {
		constexpr uint32_t kFootprints = 4000;
		constexpr float kPage = 128.0f / 24.0f; // the default 24 texels a world unit
		const std::array<double, 6> offsets = { 0.0, -1.0, 2.0, -0.06, -0.5, 0.9 };
		std::vector<Case> cases;
		for (const double offset : offsets) {
			for (uint32_t i = 0; i < kFootprints; ++i) {
				Case c;
				c.op[1] = 16;
				Set(c.a, std::exp2(4.0 + 4.0 * (i + 0.5) / kFootprints) / 24.0, kPage, offset);
				cases.push_back(c);
			}
		}
		const std::vector<uint8_t> shader = CompileRvt({ L"STOTER_CLIP=1" });
		const std::vector<uint8_t> bytes =
			slab_gpu_test::RunOnGpu(shader, { slab_gpu_test::Bytes(cases) }, cases.size() * sizeof(Result), uint32_t((cases.size() + 63) / 64));
		slab_gpu_test::Require(bytes.size() >= cases.size() * sizeof(Result), "the output is whole");
		std::vector<Result> results(cases.size());
		std::memcpy(results.data(), bytes.data(), cases.size() * sizeof(Result));
		double unbiased = 0.0;
		for (size_t o = 0; o < offsets.size(); ++o) {
			double mean = 0.0;
			for (uint32_t i = 0; i < kFootprints; ++i) {
				mean += double(results[o * kFootprints + i].U(0)) / kFootprints;
			}
			if (o == 0) {
				unbiased = mean;
				report.Control(std::abs(mean - 5.5) < 0.01, "levels 4 to 7 evenly: mean %g", mean);
				continue;
			}
			const double shift = mean - unbiased;
			const bool ok = std::abs(shift - offsets[o]) < 0.02;
			if (o < 3) {
				report.Control(ok, "a whole offset of %g shifts the level by %g", offsets[o], shift);
				if (o == 2) {
					report.ControlOk();
				}
			} else if (!ok) {
				report.Bug("stoter-F3", "mip offset %g: expected a mean shift of %g levels, got %g", offsets[o], offsets[o], shift);
			}
		}
	}

	// ---- stoter-F5 ----

	// Selection takes the light set from dimension 2 and the light in the set from 0, 1 and 3: the set's share times the light's is the
	// pair's only if the two are independent over a pixel's frames. Independent uniforms are both below a half a quarter of the time.
	void Sequence(Report& report) {
		const Kernel kernel(PSHADER_STOCHASTIC_SHADER);
		kernel.Echo(report);
		constexpr uint32_t kPixels = 48, kFrames = 2048, kDimensions = 4;
		Rng rng(report.seed);
		std::vector<Case> cases;
		cases.reserve(size_t(kPixels) * kFrames * kDimensions);
		for (uint32_t p = 0; p < kPixels; ++p) {
			const uint32_t x = rng.Below(3840), y = rng.Below(2160);
			for (uint32_t f = 0; f < kFrames; ++f) {
				for (uint32_t d = 0; d < kDimensions; ++d) {
					Case c;
					c.op[0] = 6;
					c.op[1] = x;
					c.op[2] = y;
					c.op[3] = f;
					c.a[0] = float(d);
					cases.push_back(c);
				}
			}
		}
		const std::vector<Result> results = kernel.Run(cases);
		const auto value = [&](uint32_t p, uint32_t f, uint32_t d) { return results[(size_t(p) * kFrames + f) * kDimensions + d].F(3); };
		for (uint32_t p = 0; p < kPixels; ++p) {
			for (uint32_t d = 0; d < kDimensions; ++d) {
				uint32_t below = 0;
				for (uint32_t f = 0; f < kFrames; ++f) {
					below += value(p, f, d) < 0.5f ? 1u : 0u;
				}
				const double share = double(below) / kFrames;
				report.Control(std::abs(share - 0.5) < 0.02, "dimension %u alone is below a half %g of the time", d, share);
			}
		}
		report.ControlOk();
		for (const uint32_t light : { 0u, 1u, 3u }) {
			double least = 1.0, most = 0.0;
			for (uint32_t p = 0; p < kPixels; ++p) {
				uint32_t both = 0;
				for (uint32_t f = 0; f < kFrames; ++f) {
					both += value(p, f, 2) < 0.5f && value(p, f, light) < 0.5f ? 1u : 0u;
				}
				least = std::min(least, double(both) / kFrames);
				most = std::max(most, double(both) / kFrames);
			}
			if (least < 0.17 || most > 0.33) {
				report.Bug("stoter-F5", "dimensions 2 and %u both below a half: expected 0.25 of the frames at each pixel, got %g to %g", light, least, most);
			}
		}
	}

} // namespace

int main(int argc, char** argv) {
	return Main(argc, argv, { { "window", Window }, { "mipoffset", MipOffset }, { "sequence", Sequence } });
}
