#pragma once
// Runs the renderer's kernels that write indirect dispatch arguments and those that take their work from such a dispatch.
// Shared by the limits_*_gpu_test.cpp files.
//
// The shader files need BasicRenderer's shader preprocessor and generated headers, which raw DXC does not have. So a test
// compiles the functions' own text, cut from the production files at run time.
#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

#include "SlabGpuHarness.h"

namespace limits_test {

using slab_gpu_test::Check;
using slab_gpu_test::ComPtr;
using slab_gpu_test::MakeBuffer;
using slab_gpu_test::Require;

inline constexpr uint32_t kRootConstants = 48; // MiscUintRootConstants (orgModuleAbi.hlsli)
inline constexpr uint32_t kMaxGroups = D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION;

// With plain line ends, whatever git checked out: the tests look for text of more than one line.
inline std::string ReadText(const char* path) {
	std::ifstream file(path, std::ios::binary);
	Require(file.good(), std::string(path) + " is missing");
	std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
	std::erase(text, '\r');
	return text;
}

// The entry point with its attributes, from "[numthreads" to the brace that closes it.
inline std::string EntryPoint(const std::string& source, const std::string& name) {
	const size_t at = source.find("void " + name + "(");
	Require(at != std::string::npos, "the shader has no " + name);
	const size_t begin = source.rfind("[numthreads", at);
	Require(begin != std::string::npos, name + " has no [numthreads]");
	size_t end = source.find('{', at);
	Require(end != std::string::npos, name + " has no body");
	for (int depth = 0; end < source.size(); ++end) {
		if (source[end] == '{') ++depth;
		if (source[end] == '}' && --depth == 0) return source.substr(begin, end + 1 - begin);
	}
	throw std::runtime_error(name + " does not end");
}

// The text from `first` up to `last`.
inline std::string Between(const std::string& source, const std::string& first, const std::string& last) {
	const size_t begin = source.find(first);
	Require(begin != std::string::npos, "the shader has no \"" + first + "\"");
	const size_t end = source.find(last, begin);
	Require(end != std::string::npos, "the shader has no \"" + last + "\" after \"" + first + "\"");
	return source.substr(begin, end - begin);
}

struct Groups {
	uint32_t x = 0, y = 0, z = 0;
};

// Every dimension is one D3D12 takes, and the groups cover the list.
inline bool Valid(const Groups& groups, uint32_t count, uint32_t itemsPerGroup) {
	return groups.x <= kMaxGroups && groups.y <= kMaxGroups && groups.z <= kMaxGroups &&
		uint64_t{ groups.x } * groups.y * groups.z * itemsPerGroup >= count;
}

// Buffers and kernels on the test device. Buffer i is heap slot 2 i as an SRV and 2 i + 1 as a UAV; root constants are at b4.
// Every Run is a command list of its own, so the buffers are back in the common state between them.
class Gpu {
public:
	static constexpr uint32_t kMaxBuffers = 16;

	Gpu() {
		bool isWarp = false;
		m_device = slab_gpu_test::TestDevice(isWarp);
		D3D12_ROOT_PARAMETER1 constants{};
		constants.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
		constants.Constants = { 4, 0, kRootConstants };
		D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{};
		desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
		desc.Desc_1_1 = { 1, &constants, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED };
		ComPtr<ID3DBlob> blob, errors;
		Check(D3D12SerializeVersionedRootSignature(&desc, &blob, &errors), "root signature");
		Check(m_device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&m_root)), "root");
		D3D12_DESCRIPTOR_HEAP_DESC heapDesc{ D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 2u * kMaxBuffers, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0 };
		Check(m_device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&m_heap)), "descriptor heap");
		Check(m_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_fence)), "fence");
	}

	static uint32_t Srv(uint32_t buffer) { return 2u * buffer; }
	static uint32_t Uav(uint32_t buffer) { return 2u * buffer + 1u; }

	// Structured buffer `index` of `words` zeroed words.
	// strideWords 0: raw views.
	void MakeWords(uint32_t index, uint32_t words, uint32_t strideWords = 1u) {
		const bool raw = strideWords == 0u;
		if (raw) strideWords = 1u;
		Require(index < kMaxBuffers, "too many buffers");
		m_buffers[index] = MakeBuffer(m_device, D3D12_HEAP_TYPE_DEFAULT, size_t{ words } * 4u, D3D12_RESOURCE_STATE_COMMON,
			D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
		m_words[index] = words;
		const UINT step = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
		D3D12_CPU_DESCRIPTOR_HANDLE slot = m_heap->GetCPUDescriptorHandleForHeapStart();
		slot.ptr += size_t{ step } * Srv(index);
		D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
		srv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
		srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		srv.Buffer.NumElements = words / strideWords;
		srv.Buffer.StructureByteStride = raw ? 0u : strideWords * 4u;
		srv.Buffer.Flags = raw ? D3D12_BUFFER_SRV_FLAG_RAW : D3D12_BUFFER_SRV_FLAG_NONE;
		srv.Format = raw ? DXGI_FORMAT_R32_TYPELESS : DXGI_FORMAT_UNKNOWN;
		m_device->CreateShaderResourceView(m_buffers[index].Get(), &srv, slot);
		slot.ptr += step;
		D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
		uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
		uav.Buffer.NumElements = words / strideWords;
		uav.Buffer.StructureByteStride = raw ? 0u : strideWords * 4u;
		uav.Buffer.Flags = raw ? D3D12_BUFFER_UAV_FLAG_RAW : D3D12_BUFFER_UAV_FLAG_NONE;
		uav.Format = raw ? DXGI_FORMAT_R32_TYPELESS : DXGI_FORMAT_UNKNOWN;
		m_device->CreateUnorderedAccessView(m_buffers[index].Get(), nullptr, &uav, slot);
	}

	void Write(uint32_t index, const std::vector<uint32_t>& words) {
		Require(words.size() <= m_words[index], "the data does not fit its buffer");
		const size_t bytes = words.size() * 4u;
		auto upload = MakeBuffer(m_device, D3D12_HEAP_TYPE_UPLOAD, bytes, D3D12_RESOURCE_STATE_GENERIC_READ);
		void* memory = nullptr;
		Check(upload->Map(0, nullptr, &memory), "map upload");
		std::memcpy(memory, words.data(), bytes);
		upload->Unmap(0, nullptr);
		Submit([&](ID3D12GraphicsCommandList* list) { list->CopyBufferRegion(m_buffers[index].Get(), 0, upload.Get(), 0, bytes); });
	}

	std::vector<uint32_t> Read(uint32_t index) {
		const size_t bytes = size_t{ m_words[index] } * 4u;
		auto readback = MakeBuffer(m_device, D3D12_HEAP_TYPE_READBACK, bytes, D3D12_RESOURCE_STATE_COPY_DEST);
		Submit([&](ID3D12GraphicsCommandList* list) { list->CopyBufferRegion(readback.Get(), 0, m_buffers[index].Get(), 0, bytes); });
		std::vector<uint32_t> result(m_words[index]);
		void* memory = nullptr;
		Check(readback->Map(0, nullptr, &memory), "map readback");
		std::memcpy(result.data(), memory, bytes);
		readback->Unmap(0, nullptr);
		return result;
	}

	// `body` has the entry point `entry`. `name` names the temporary file.
	static std::vector<uint8_t> CompileDxil(const std::string& name, const std::string& entry, const std::string& body, const std::vector<std::wstring>& includes) {
		std::string text = "cbuffer Constants : register(b4) { uint4 g_constants[12]; };\n";
		for (uint32_t i = 0; i < kRootConstants; ++i) {
			text += "#define UintRootConstant" + std::to_string(i) + " g_constants[" + std::to_string(i / 4u) + "]." + "xyzw"[i % 4u] + "\n";
		}
		text += body + "\n";
		const std::filesystem::path path = std::filesystem::temp_directory_path() / ("limits_" + name + ".hlsl");
		{
			std::ofstream out(path, std::ios::binary);
			out << text;
			Require(out.good(), "the shader could not be written");
		}
		std::vector<std::wstring> defines;
		if (entry != "CSMain") defines.push_back(std::wstring(entry.begin(), entry.end()) + L"=CSMain");
		auto shader = slab_gpu_test::CompileComputeShader(path.c_str(), includes, defines, nullptr, L"cs_6_6");
		std::error_code ignored;
		std::filesystem::remove(path, ignored);
		return shader;
	}

	ComPtr<ID3D12PipelineState> Compile(const std::string& name, const std::string& entry, const std::string& body,
		const std::vector<std::wstring>& includes) {
		const auto shader = CompileDxil(name, entry, body, includes);
		D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
		desc.pRootSignature = m_root.Get();
		desc.CS = { shader.data(), shader.size() };
		ComPtr<ID3D12PipelineState> pipeline;
		Check(m_device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&pipeline)), "pipeline");
		return pipeline;
	}

	void Run(ID3D12PipelineState* pipeline, const std::array<uint32_t, kRootConstants>& constants, const Groups& groups) {
		Require(groups.x <= kMaxGroups && groups.y <= kMaxGroups && groups.z <= kMaxGroups, "the dispatch is larger than D3D12 allows");
		Submit([&](ID3D12GraphicsCommandList* list) {
			ID3D12DescriptorHeap* heaps[] = { m_heap.Get() };
			list->SetDescriptorHeaps(1, heaps);
			list->SetComputeRootSignature(m_root.Get());
			list->SetPipelineState(pipeline);
			list->SetComputeRoot32BitConstants(0, kRootConstants, constants.data(), 0);
			list->Dispatch(groups.x, groups.y, groups.z);
		});
	}

	// For lists of more than one step: the caller transitions the buffers, which are in the common state before and after.
	ID3D12Resource* Buffer(uint32_t index) const { return m_buffers[index].Get(); }
	ID3D12Device* Device() const { return m_device; }
	void Bind(ID3D12GraphicsCommandList* list) const {
		ID3D12DescriptorHeap* heaps[] = { m_heap.Get() };
		list->SetDescriptorHeaps(1, heaps);
		list->SetComputeRootSignature(m_root.Get());
	}
	void Execute(const std::function<void(ID3D12GraphicsCommandList*)>& record) { Submit(record); }

private:
	template <class Record>
	void Submit(Record&& record) {
		ComPtr<ID3D12CommandAllocator> allocator;
		Check(m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COMPUTE, IID_PPV_ARGS(&allocator)), "allocator");
		ComPtr<ID3D12GraphicsCommandList> list;
		Check(m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COMPUTE, allocator.Get(), nullptr, IID_PPV_ARGS(&list)), "list");
		record(list.Get());
		Check(list->Close(), "close");
		ID3D12CommandQueue* const queue = slab_gpu_test::TestQueue(m_device);
		ID3D12CommandList* lists[] = { list.Get() };
		queue->ExecuteCommandLists(1, lists);
		Check(queue->Signal(m_fence.Get(), ++m_fenceValue), "signal");
		Check(m_fence->SetEventOnCompletion(m_fenceValue, nullptr), "wait");
		Check(m_device->GetDeviceRemovedReason(), "device removed");
	}

	ID3D12Device* m_device = nullptr;
	ComPtr<ID3D12RootSignature> m_root;
	ComPtr<ID3D12DescriptorHeap> m_heap;
	ComPtr<ID3D12Fence> m_fence;
	uint64_t m_fenceValue = 0;
	std::array<ComPtr<ID3D12Resource>, kMaxBuffers> m_buffers;
	std::array<uint32_t, kMaxBuffers> m_words{};
};

// How many of the first `count` entries were not visited exactly once, and any visit past them.
inline uint32_t WrongVisits(const std::vector<uint32_t>& visits, uint32_t count) {
	uint32_t wrong = 0;
	for (size_t i = 0; i < visits.size(); ++i) wrong += visits[i] != (i < count ? 1u : 0u) ? 1u : 0u;
	return wrong;
}

} // namespace limits_test
