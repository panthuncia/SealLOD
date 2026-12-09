#pragma once

// The slab GPU tests' harness: compile a compute shader with the vendored DXC (loaded from the runtime directory) and run it
// once on WARP with structured-buffer inputs bound as root SRVs t0..tN-1 and one output as root UAV u0. Plain D3D12: no
// renderer device or shader cache. Used by SlabGpuTests, SlabComposeGpuTests and SlabSurfaceGpuTests.

#include <Windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include "ThirdParty/DirectX/dxcapi.h"

namespace slab_gpu_test {

	using Microsoft::WRL::ComPtr;

	inline void Require(bool condition, const std::string& message) {
		if (!condition) {
			throw std::runtime_error(message);
		}
	}

	inline void Check(HRESULT hr, const char* what) {
		if (FAILED(hr)) {
			char buffer[128];
			std::snprintf(buffer, sizeof(buffer), "%s failed: 0x%08lx", what, static_cast<unsigned long>(hr));
			throw std::runtime_error(buffer);
		}
	}

	// Compiles entry point CSMain as cs_6_0 at -O3, with includeDirectory on the include path and each define (NAME=VALUE).
	// instructionCount, when given, receives the DXIL instruction count (disassembly lines that compute or call). target
	// overrides the profile (MaterialsNodeImportGpuTests also compiles at the renderer's default, cs_6_6).
	inline std::vector<uint8_t> CompileComputeShader(const wchar_t* path, const std::vector<std::wstring>& includeDirectories,
		const std::vector<std::wstring>& defines = {}, uint32_t* instructionCount = nullptr, const wchar_t* target = L"cs_6_0");

	inline std::vector<uint8_t> CompileComputeShader(const wchar_t* path, const wchar_t* includeDirectory, const std::vector<std::wstring>& defines = {},
		uint32_t* instructionCount = nullptr) {
		return CompileComputeShader(path, std::vector<std::wstring>{ includeDirectory }, defines, instructionCount);
	}

	// As above, with several include directories, searched in order (SlabKindGenericGpuTests puts its generated registered
	// kinds' dispatch ahead of the runtime directory's stub).
	inline std::vector<uint8_t> CompileComputeShader(const wchar_t* path, const std::vector<std::wstring>& includeDirectories,
		const std::vector<std::wstring>& defines, uint32_t* instructionCount, const wchar_t* target) {
		HMODULE dxc = LoadLibraryW(L"dxcompiler.dll");
		Require(dxc != nullptr, "dxcompiler.dll not found (the test runs from the renderer's runtime directory)");
		auto create = reinterpret_cast<DxcCreateInstanceProc>(GetProcAddress(dxc, "DxcCreateInstance"));
		Require(create != nullptr, "DxcCreateInstance missing");
		ComPtr<IDxcUtils> utils;
		ComPtr<IDxcCompiler3> compiler;
		Check(create(CLSID_DxcUtils, IID_PPV_ARGS(&utils)), "DxcUtils");
		Check(create(CLSID_DxcCompiler, IID_PPV_ARGS(&compiler)), "DxcCompiler");
		ComPtr<IDxcIncludeHandler> includes;
		Check(utils->CreateDefaultIncludeHandler(&includes), "include handler");
		ComPtr<IDxcBlobEncoding> source;
		Check(utils->LoadFile(path, nullptr, &source), "load shader");
		std::vector<const wchar_t*> arguments = { path, L"-T", target, L"-E", L"CSMain", L"-O3" };
		for (const std::wstring& directory : includeDirectories) {
			arguments.push_back(L"-I");
			arguments.push_back(directory.c_str());
		}
		for (const std::wstring& define : defines) {
			arguments.push_back(L"-D");
			arguments.push_back(define.c_str());
		}
		DxcBuffer buffer{ source->GetBufferPointer(), source->GetBufferSize(), DXC_CP_ACP };
		ComPtr<IDxcResult> result;
		Check(compiler->Compile(&buffer, arguments.data(), static_cast<UINT32>(arguments.size()), includes.Get(), IID_PPV_ARGS(&result)), "Compile");
		HRESULT status = S_OK;
		result->GetStatus(&status);
		ComPtr<IDxcBlobUtf8> errors;
		result->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(&errors), nullptr);
		if (FAILED(status)) {
			throw std::runtime_error(std::string("shader compile failed: ") + (errors ? errors->GetStringPointer() : "?"));
		}
		ComPtr<IDxcBlob> object;
		Check(result->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&object), nullptr), "object");
		if (instructionCount) {
			DxcBuffer objectBuffer{ object->GetBufferPointer(), object->GetBufferSize(), 0 };
			ComPtr<IDxcResult> disassembly;
			Check(compiler->Disassemble(&objectBuffer, IID_PPV_ARGS(&disassembly)), "Disassemble");
			ComPtr<IDxcBlobUtf8> text;
			Check(disassembly->GetOutput(DXC_OUT_DISASSEMBLY, IID_PPV_ARGS(&text), nullptr), "disassembly");
			// Instructions are the indented lines of function bodies: "  %x = ...", "  call ...", "  br ...", "  ret ...".
			uint32_t count = 0;
			const char* p = text->GetStringPointer();
			while (*p) {
				const char* end = std::strchr(p, '\n');
				const size_t length = end ? size_t(end - p) : std::strlen(p);
				if (length > 2 && p[0] == ' ' && p[1] == ' ' && p[2] != ' ' && p[2] != ';') {
					++count;
				}
				p += length + (end ? 1 : 0);
			}
			*instructionCount = count;
		}
		const auto* bytes = static_cast<const uint8_t*>(object->GetBufferPointer());
		return { bytes, bytes + object->GetBufferSize() };
	}

	inline ComPtr<ID3D12Resource> MakeBuffer(ID3D12Device* device, D3D12_HEAP_TYPE heap, size_t bytes, D3D12_RESOURCE_STATES state,
		D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE) {
		D3D12_HEAP_PROPERTIES properties{};
		properties.Type = heap;
		D3D12_RESOURCE_DESC desc{};
		desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		desc.Width = bytes;
		desc.Height = 1;
		desc.DepthOrArraySize = 1;
		desc.MipLevels = 1;
		desc.SampleDesc.Count = 1;
		desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
		desc.Flags = flags;
		ComPtr<ID3D12Resource> resource;
		Check(device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&resource)), "buffer");
		return resource;
	}

	// Raw bytes of a vector of trivially copyable elements.
	template <class T>
	std::vector<uint8_t> Bytes(const std::vector<T>& values) {
		const auto* begin = reinterpret_cast<const uint8_t*>(values.data());
		return { begin, begin + values.size() * sizeof(T) };
	}

	// Runs the shader once over groupsX groups, inputs[i] bound as root SRV ti, and returns the outputBytes of the UAV u0.
	// Serialized process-wide: WARP's shader JIT crashes intermittently (d3d10warp FeCleanup::Pass2, in Task_CompileShader)
	// when several WARP devices compile at once, seen in 6 of 48 loaded SlabComposeGpuTests runs (2026-12-07). DXC
	// compiles, the slow part, stay concurrent.
	inline std::vector<uint8_t> RunOnWarp(const std::vector<uint8_t>& shader, const std::vector<std::vector<uint8_t>>& inputs, size_t outputBytes,
		uint32_t groupsX) {
		static std::mutex warpMutex;
		const std::lock_guard<std::mutex> lock(warpMutex);
		ComPtr<IDXGIFactory6> factory;
		Check(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)), "factory");
		ComPtr<IDXGIAdapter> warp;
		Check(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)), "WARP adapter");
		ComPtr<ID3D12Device> device;
		Check(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)), "device");

		std::vector<D3D12_ROOT_PARAMETER> parameters(inputs.size() + 1);
		for (size_t i = 0; i < inputs.size(); ++i) {
			parameters[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
			parameters[i].Descriptor.ShaderRegister = static_cast<UINT>(i);
			parameters[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
		}
		parameters.back().ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
		parameters.back().Descriptor.ShaderRegister = 0;
		parameters.back().ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
		D3D12_ROOT_SIGNATURE_DESC rootDesc{ static_cast<UINT>(parameters.size()), parameters.data(), 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
		ComPtr<ID3DBlob> rootBlob;
		ComPtr<ID3DBlob> rootErrors;
		Check(D3D12SerializeRootSignature(&rootDesc, D3D_ROOT_SIGNATURE_VERSION_1, &rootBlob, &rootErrors), "root signature");
		ComPtr<ID3D12RootSignature> root;
		Check(device->CreateRootSignature(0, rootBlob->GetBufferPointer(), rootBlob->GetBufferSize(), IID_PPV_ARGS(&root)), "root");
		D3D12_COMPUTE_PIPELINE_STATE_DESC psoDesc{};
		psoDesc.pRootSignature = root.Get();
		psoDesc.CS = { shader.data(), shader.size() };
		ComPtr<ID3D12PipelineState> pso;
		Check(device->CreateComputePipelineState(&psoDesc, IID_PPV_ARGS(&pso)), "pipeline");

		D3D12_COMMAND_QUEUE_DESC queueDesc{};
		queueDesc.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
		ComPtr<ID3D12CommandQueue> queue;
		Check(device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&queue)), "queue");
		ComPtr<ID3D12CommandAllocator> allocator;
		Check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COMPUTE, IID_PPV_ARGS(&allocator)), "allocator");
		ComPtr<ID3D12GraphicsCommandList> list;
		Check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COMPUTE, allocator.Get(), pso.Get(), IID_PPV_ARGS(&list)), "list");

		std::vector<ComPtr<ID3D12Resource>> keep;
		std::vector<ComPtr<ID3D12Resource>> gpuInputs;
		std::vector<D3D12_RESOURCE_BARRIER> barriers;
		for (const auto& bytes : inputs) {
			auto upload = MakeBuffer(device.Get(), D3D12_HEAP_TYPE_UPLOAD, bytes.size(), D3D12_RESOURCE_STATE_GENERIC_READ);
			auto input = MakeBuffer(device.Get(), D3D12_HEAP_TYPE_DEFAULT, bytes.size(), D3D12_RESOURCE_STATE_COPY_DEST);
			void* mapped = nullptr;
			Check(upload->Map(0, nullptr, &mapped), "map upload");
			std::memcpy(mapped, bytes.data(), bytes.size());
			upload->Unmap(0, nullptr);
			list->CopyBufferRegion(input.Get(), 0, upload.Get(), 0, bytes.size());
			D3D12_RESOURCE_BARRIER barrier{};
			barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
			barrier.Transition.pResource = input.Get();
			barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
			barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
			barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
			barriers.push_back(barrier);
			keep.push_back(upload);
			gpuInputs.push_back(input);
		}
		auto output = MakeBuffer(device.Get(), D3D12_HEAP_TYPE_DEFAULT, outputBytes, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
			D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
		auto readback = MakeBuffer(device.Get(), D3D12_HEAP_TYPE_READBACK, outputBytes, D3D12_RESOURCE_STATE_COPY_DEST);
		list->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
		list->SetComputeRootSignature(root.Get());
		// Root SRV/UAV views of structured buffers: the shader reads the element count from the stride it declares.
		for (size_t i = 0; i < gpuInputs.size(); ++i) {
			list->SetComputeRootShaderResourceView(static_cast<UINT>(i), gpuInputs[i]->GetGPUVirtualAddress());
		}
		list->SetComputeRootUnorderedAccessView(static_cast<UINT>(gpuInputs.size()), output->GetGPUVirtualAddress());
		list->Dispatch(groupsX, 1, 1);
		D3D12_RESOURCE_BARRIER barrier{};
		barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
		barrier.Transition.pResource = output.Get();
		barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
		barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
		barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
		list->ResourceBarrier(1, &barrier);
		list->CopyBufferRegion(readback.Get(), 0, output.Get(), 0, outputBytes);
		Check(list->Close(), "close");
		ID3D12CommandList* lists[] = { list.Get() };
		queue->ExecuteCommandLists(1, lists);
		ComPtr<ID3D12Fence> fence;
		Check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "fence");
		Check(queue->Signal(fence.Get(), 1), "signal");
		HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
		Check(fence->SetEventOnCompletion(1, event), "event");
		// Bounded, so a shader that never finishes fails the test instead of hanging it until ctest's timeout.
		if (WaitForSingleObject(event, 45000) != WAIT_OBJECT_0) {
			// Releasing the device would wait on the dispatch, so report and leave now.
			std::fputs("WARP dispatch did not finish within 45 s\n", stderr);
			std::fflush(stderr);
			std::_Exit(1);
		}
		CloseHandle(event);
		Check(device->GetDeviceRemovedReason(), "device removed");

		std::vector<uint8_t> values(outputBytes);
		void* mapped = nullptr;
		Check(readback->Map(0, nullptr, &mapped), "map readback");
		std::memcpy(values.data(), mapped, outputBytes);
		readback->Unmap(0, nullptr);
		return values;
	}

} // namespace slab_gpu_test
