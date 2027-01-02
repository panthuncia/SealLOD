#pragma once

// The slab GPU tests' harness: compile a compute shader with the vendored DXC (loaded from the runtime directory) and run it
// once with structured-buffer inputs bound as root SRVs t0..tN-1 and one output as root UAV u0. Plain D3D12: no renderer
// device. Used by the slab and materials GPU tests.
//
// Device: the hardware GPU by default (the first high-performance adapter that is not software), WARP when
// BR_GPU_TESTS_WARP=1 or no hardware adapter exists. WARP is the cross-check: tolerances hold on both. One device per process.
//
// DXIL cache: compiles are cached under %TEMP%/br_gpu_tests_dxil (BR_GPU_TESTS_DXIL_CACHE overrides the directory; "off"
// disables it). An entry is keyed by the source, the arguments and dxcompiler.dll's size and time, and lists every file the
// compile included with its content hash; a changed include misses. A warm rerun compiles nothing.

#include <Windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "ThirdParty/DirectX/dxcapi.h"
#include "../src/Pipeline/ShaderCompilation/DxcScalableMalloc.h"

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

	namespace detail {
		inline uint64_t Fnv64(const void* data, size_t size, uint64_t h = 1469598103934665603ull) {
			const auto* p = static_cast<const uint8_t*>(data);
			for (size_t i = 0; i < size; ++i) {
				h = (h ^ p[i]) * 1099511628211ull;
			}
			return h;
		}

		inline bool ReadFileBytes(const std::filesystem::path& path, std::string& out) {
			std::ifstream in(path, std::ios::binary);
			if (!in) {
				return false;
			}
			std::ostringstream buffer;
			buffer << in.rdbuf();
			out = buffer.str();
			return true;
		}

		inline uint64_t FileHash(const std::filesystem::path& path) {
			std::string bytes;
			return ReadFileBytes(path, bytes) ? Fnv64(bytes.data(), bytes.size()) : 0ull;
		}

		// The cache directory, empty when the cache is off.
		inline std::filesystem::path DxilCacheDirectory() {
			static const std::filesystem::path directory = [] {
				std::filesystem::path d;
				if (const char* env = std::getenv("BR_GPU_TESTS_DXIL_CACHE")) {
					if (std::string(env) == "off") {
						return std::filesystem::path();
					}
					d = env;
				} else {
					std::error_code ec;
					d = std::filesystem::temp_directory_path(ec) / "br_gpu_tests_dxil";
					if (ec) {
						return std::filesystem::path();
					}
				}
				std::error_code ec;
				std::filesystem::create_directories(d, ec);
				return ec ? std::filesystem::path() : d;
			}();
			return directory;
		}

		// A file a compile read, with the hash of the bytes it read (not of the file afterwards: a file saved during the compile
		// must not vouch for a binary made from its old text).
		struct Dependency {
			std::filesystem::path path;
			uint64_t hash;
		};

		// Wraps DXC's default include handler and records the files it opened, hashed as DXC got them.
		class RecordingIncludeHandler final : public IDxcIncludeHandler {
		public:
			explicit RecordingIncludeHandler(ComPtr<IDxcIncludeHandler> inner) : m_inner(std::move(inner)) {}
			HRESULT STDMETHODCALLTYPE LoadSource(LPCWSTR filename, IDxcBlob** includeSource) override {
				const HRESULT hr = m_inner->LoadSource(filename, includeSource);
				if (SUCCEEDED(hr) && filename && includeSource && *includeSource) {
					files.push_back({ filename, Fnv64((*includeSource)->GetBufferPointer(), (*includeSource)->GetBufferSize()) });
				}
				return hr;
			}
			HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override {
				if (riid == __uuidof(IDxcIncludeHandler) || riid == __uuidof(IUnknown)) {
					*object = static_cast<IDxcIncludeHandler*>(this);
					AddRef();
					return S_OK;
				}
				*object = nullptr;
				return E_NOINTERFACE;
			}
			ULONG STDMETHODCALLTYPE AddRef() override { return ++m_refs; }
			ULONG STDMETHODCALLTYPE Release() override { return --m_refs; } // stack-owned
			std::vector<Dependency> files;

		private:
			ComPtr<IDxcIncludeHandler> m_inner;
			std::atomic<ULONG> m_refs{ 1 };
		};

		// Entry layout: "dxil2\n", instruction count, dependency count, then per dependency its hash and path, then the DXIL. dxil2:
		// the hashes are of the bytes the compile read (dxil1 hashed the files after the compile).
		inline bool LoadCachedDxil(const std::filesystem::path& entry, std::vector<uint8_t>& dxil, uint32_t& instructions) {
			std::string bytes;
			if (!ReadFileBytes(entry, bytes)) {
				return false;
			}
			std::istringstream in(bytes);
			std::string magic;
			std::getline(in, magic);
			if (magic != "dxil2") {
				return false;
			}
			size_t dependencies = 0;
			in >> instructions >> dependencies;
			for (size_t i = 0; i < dependencies; ++i) {
				uint64_t hash = 0;
				in >> hash;
				in.get();
				std::string path;
				std::getline(in, path);
				if (!in || FileHash(std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(path.data()), path.size()))) != hash) {
					return false;
				}
			}
			size_t size = 0;
			in >> size;
			in.get();
			if (!in || size == 0) {
				return false;
			}
			dxil.resize(size);
			in.read(reinterpret_cast<char*>(dxil.data()), static_cast<std::streamsize>(size));
			return static_cast<size_t>(in.gcount()) == size;
		}

		inline void StoreCachedDxil(const std::filesystem::path& entry, const std::vector<uint8_t>& dxil, uint32_t instructions,
			const std::vector<Dependency>& dependencies) {
			std::ostringstream out;
			out << "dxil2\n" << instructions << ' ' << dependencies.size() << '\n';
			for (const Dependency& dependency : dependencies) {
				const std::u8string utf8 = dependency.path.u8string();
				out << dependency.hash << ' ' << std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size()) << '\n';
			}
			out << dxil.size() << '\n';
			out.write(reinterpret_cast<const char*>(dxil.data()), static_cast<std::streamsize>(dxil.size()));
			// Written beside and renamed, so a parallel test never reads half an entry.
			static std::atomic<uint32_t> serial{ 0 };
			std::filesystem::path temporary = entry;
			temporary += "." + std::to_string(GetCurrentProcessId()) + "." + std::to_string(serial++) + ".tmp";
			{
				std::ofstream file(temporary, std::ios::binary);
				const std::string text = out.str();
				file.write(text.data(), static_cast<std::streamsize>(text.size()));
				if (!file) {
					return;
				}
			}
			if (!MoveFileExW(temporary.c_str(), entry.c_str(), MOVEFILE_REPLACE_EXISTING)) {
				std::error_code ec;
				std::filesystem::remove(temporary, ec);
			}
		}
	} // namespace detail

	// Compiles entry point CSMain as cs_6_0 at -O3, with includeDirectory on the include path and each define (NAME=VALUE).
	// instructionCount, when given, receives the DXIL instruction count (disassembly lines that compute or call). target
	// overrides the profile (MaterialsNodeImportGpuTests also compiles at the renderer's default, cs_6_6).
	// text, when given, is the source; path then only names it, and no such file is read.
	inline std::vector<uint8_t> CompileComputeShader(const wchar_t* path, const std::vector<std::wstring>& includeDirectories,
		const std::vector<std::wstring>& defines = {}, uint32_t* instructionCount = nullptr, const wchar_t* target = L"cs_6_0",
		const std::string* text = nullptr);

	// Compiles a text the test made. It never is a file: under one name in the temporary folder, tests that run at the same time (ctest
	// -j, or another checkout's) fail to open it, or compile each other's text.
	inline std::vector<uint8_t> CompileComputeShaderText(const std::string& name, const std::string& text,
		const std::vector<std::wstring>& includeDirectories, const std::vector<std::wstring>& defines, const wchar_t* target) {
		// In a folder that does not exist, so that an include is found in includeDirectories and not in the working directory.
		const std::wstring path = L"generated/" + std::wstring(name.begin(), name.end()) + L".hlsl";
		return CompileComputeShader(path.c_str(), includeDirectories, defines, nullptr, target, &text);
	}

	inline std::vector<uint8_t> CompileComputeShader(const wchar_t* path, const wchar_t* includeDirectory, const std::vector<std::wstring>& defines = {},
		uint32_t* instructionCount = nullptr) {
		return CompileComputeShader(path, std::vector<std::wstring>{ includeDirectory }, defines, instructionCount);
	}

	// As above, with several include directories, searched in order (SlabKindGenericGpuTests puts its generated registered
	// kinds' dispatch ahead of the runtime directory's stub).
	inline std::vector<uint8_t> CompileComputeShader(const wchar_t* path, const std::vector<std::wstring>& includeDirectories,
		const std::vector<std::wstring>& defines, uint32_t* instructionCount, const wchar_t* target, const std::string* text) {
		HMODULE dxc = LoadLibraryW(L"dxcompiler.dll");
		Require(dxc != nullptr, "dxcompiler.dll not found (the test runs from the renderer's runtime directory)");
		auto create = reinterpret_cast<DxcCreateInstanceProc>(GetProcAddress(dxc, "DxcCreateInstance"));
		Require(create != nullptr, "DxcCreateInstance missing");
		ComPtr<IDxcUtils> utils;
		ComPtr<IDxcCompiler3> compiler;
		// On tbbmalloc when it and DxcCreateInstance2 exist, as the renderer's: the tests compile on several threads.
		auto create2 = reinterpret_cast<DxcCreateInstance2Proc>(GetProcAddress(dxc, "DxcCreateInstance2"));
		if (IMalloc* malloc = br::DxcScalableMalloc::Instance(); malloc && create2) {
			Check(create2(malloc, CLSID_DxcUtils, IID_PPV_ARGS(&utils)), "DxcUtils on tbbmalloc");
			Check(create2(malloc, CLSID_DxcCompiler, IID_PPV_ARGS(&compiler)), "DxcCompiler on tbbmalloc");
		} else {
			Check(create(CLSID_DxcUtils, IID_PPV_ARGS(&utils)), "DxcUtils");
			Check(create(CLSID_DxcCompiler, IID_PPV_ARGS(&compiler)), "DxcCompiler");
		}
		ComPtr<IDxcIncludeHandler> defaultIncludes;
		Check(utils->CreateDefaultIncludeHandler(&defaultIncludes), "include handler");
		detail::RecordingIncludeHandler includes(defaultIncludes);
		std::vector<const wchar_t*> arguments = { path, L"-T", target, L"-E", L"CSMain", L"-O3" };
		for (const std::wstring& directory : includeDirectories) {
			arguments.push_back(L"-I");
			arguments.push_back(directory.c_str());
		}
		for (const std::wstring& define : defines) {
			arguments.push_back(L"-D");
			arguments.push_back(define.c_str());
		}
		// BR_GPU_TESTS_DXC_ARGS: extra DXC arguments, space separated (for example -Od), for bisecting a device difference.
		static const std::vector<std::wstring> extraArguments = [] {
			std::vector<std::wstring> extra;
			if (const char* env = std::getenv("BR_GPU_TESTS_DXC_ARGS")) {
				std::istringstream in(env);
				std::string word;
				while (in >> word) {
					extra.emplace_back(word.begin(), word.end());
				}
			}
			return extra;
		}();
		for (const std::wstring& argument : extraArguments) {
			arguments.push_back(argument.c_str());
		}
		// The cache entry: the arguments, the text if it is no file, the compiler binary and whether an instruction count is wanted.
		const std::filesystem::path cacheDirectory = detail::DxilCacheDirectory();
		std::filesystem::path cacheEntry;
		if (!cacheDirectory.empty()) {
			wchar_t dllPath[MAX_PATH] = {};
			GetModuleFileNameW(dxc, dllPath, MAX_PATH);
			WIN32_FILE_ATTRIBUTE_DATA dll{};
			GetFileAttributesExW(dllPath, GetFileExInfoStandard, &dll);
			uint64_t key = detail::Fnv64(&dll.nFileSizeLow, sizeof(dll.nFileSizeLow));
			key = detail::Fnv64(&dll.ftLastWriteTime, sizeof(dll.ftLastWriteTime), key);
			const uint32_t wantsCount = instructionCount ? 1u : 0u;
			key = detail::Fnv64(&wantsCount, sizeof(wantsCount), key);
			for (const wchar_t* argument : arguments) {
				key = detail::Fnv64(argument, (std::wcslen(argument) + 1) * sizeof(wchar_t), key);
			}
			if (text) {
				key = detail::Fnv64(text->data(), text->size(), key);
			}
			char name[32];
			std::snprintf(name, sizeof(name), "%016llx.dxil", static_cast<unsigned long long>(key));
			cacheEntry = cacheDirectory / name;
			std::vector<uint8_t> cached;
			uint32_t instructions = 0;
			if (detail::LoadCachedDxil(cacheEntry, cached, instructions)) {
				if (instructionCount) {
					*instructionCount = instructions;
				}
				return cached;
			}
		}
		ComPtr<IDxcBlobEncoding> source;
		if (text) {
			Check(utils->CreateBlobFromPinned(text->data(), static_cast<UINT32>(text->size()), DXC_CP_ACP, &source), "shader text");
		} else {
			Check(utils->LoadFile(path, nullptr, &source), "load shader");
		}
		DxcBuffer buffer{ source->GetBufferPointer(), source->GetBufferSize(), DXC_CP_ACP };
		ComPtr<IDxcResult> result;
		Check(compiler->Compile(&buffer, arguments.data(), static_cast<UINT32>(arguments.size()), &includes, IID_PPV_ARGS(&result)), "Compile");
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
			ComPtr<IDxcBlobUtf8> listing;
			Check(disassembly->GetOutput(DXC_OUT_DISASSEMBLY, IID_PPV_ARGS(&listing), nullptr), "disassembly");
			// Instructions are the indented lines of function bodies: "  %x = ...", "  call ...", "  br ...", "  ret ...".
			uint32_t count = 0;
			const char* p = listing->GetStringPointer();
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
		std::vector<uint8_t> dxil(bytes, bytes + object->GetBufferSize());
		if (!cacheEntry.empty()) {
			std::vector<detail::Dependency> dependencies;
			if (!text) {
				dependencies.push_back({ std::filesystem::path(path), detail::Fnv64(source->GetBufferPointer(), source->GetBufferSize()) });
			}
			dependencies.insert(dependencies.end(), includes.files.begin(), includes.files.end());
			detail::StoreCachedDxil(cacheEntry, dxil, instructionCount ? *instructionCount : 0u, dependencies);
		}
		return dxil;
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

	// True when the tests are asked to run on WARP (BR_GPU_TESTS_WARP=1).
	inline bool UseWarp() {
		static const bool warp = [] {
			const char* env = std::getenv("BR_GPU_TESTS_WARP");
			return env && env[0] != '\0' && env[0] != '0';
		}();
		return warp;
	}

	// The process's device: the first high-performance hardware adapter, or WARP (UseWarp, or no hardware adapter). Its
	// description is printed once, so a log says which device a result came from.
	inline ID3D12Device* TestDevice(bool& isWarp) {
		static std::mutex deviceMutex;
		const std::lock_guard<std::mutex> lock(deviceMutex);
		static ComPtr<ID3D12Device> device;
		static bool warp = false;
		if (!device) {
			if (const char* debug = std::getenv("BR_GPU_TESTS_DEBUG_LAYER"); debug && debug[0] == '1') {
				ComPtr<ID3D12Debug> layer;
				if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&layer)))) {
					layer->EnableDebugLayer();
				}
			}
			ComPtr<IDXGIFactory6> factory;
			Check(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)), "factory");
			ComPtr<IDXGIAdapter1> adapter;
			if (!UseWarp()) {
				for (UINT i = 0; factory->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter)) != DXGI_ERROR_NOT_FOUND; ++i) {
					DXGI_ADAPTER_DESC1 desc{};
					adapter->GetDesc1(&desc);
					if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0 &&
						SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) {
						break;
					}
					device.Reset();
					adapter.Reset();
				}
			}
			if (!device) {
				ComPtr<IDXGIAdapter> software;
				Check(factory->EnumWarpAdapter(IID_PPV_ARGS(&software)), "WARP adapter");
				Check(D3D12CreateDevice(software.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)), "device");
				Check(software.As(&adapter), "adapter");
				warp = true;
			}
			DXGI_ADAPTER_DESC1 desc{};
			adapter->GetDesc1(&desc);
			std::printf("GPU tests on %ls%s\n", desc.Description, warp ? " (WARP)" : "");
			std::fflush(stdout);
		}
		isWarp = warp;
		return device.Get();
	}

	// True when the process's device is WARP (asked for, or no hardware adapter). Creates the device.
	inline bool TestDeviceIsWarp() {
		bool warp = false;
		TestDevice(warp);
		return warp;
	}

	// The process's compute queue, shared by every RunOnGpu call. A queue per call removed the device on NVIDIA (RTX 5070
	// Laptop, 2026-12-11): with three or more queues submitting at once, SlabComposeGpuTests failed every run with
	// DXGI_ERROR_DEVICE_REMOVED before any submit returned. DRED showed no page fault and no unfinished breadcrumb, and no
	// driver event was logged. Each batch alone, the debug layer, and serialized submits all passed. So did never releasing
	// the queues, which rules out queue teardown.
	inline ID3D12CommandQueue* TestQueue(ID3D12Device* device) {
		static ComPtr<ID3D12CommandQueue> queue;
		static std::once_flag once;
		std::call_once(once, [device] {
			D3D12_COMMAND_QUEUE_DESC desc{};
			desc.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
			Check(device->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue)), "queue");
		});
		return queue.Get();
	}

	// Runs the shader once over groupsX groups, inputs[i] bound as root SRV ti, and returns the outputBytes of the UAV u0.
	// heapBuffers[i], when given, is a StructuredBuffer<uint4> at ResourceDescriptorHeap[i] (the root signature indexes the heap
	// directly; the shader needs SM 6.6), as a renderer serves its resources.
	// Each call has its own list and fence and records in parallel; every call submits to the process's one compute queue
	// (TestQueue). On WARP calls are serialized process-wide: WARP's shader JIT crashes intermittently (d3d10warp FeCleanup::Pass2, in
	// Task_CompileShader) when several WARP devices compile at once, seen in 6 of 48 loaded SlabComposeGpuTests runs
	// (2026-12-07).
	inline std::vector<uint8_t> RunOnGpu(const std::vector<uint8_t>& shader, const std::vector<std::vector<uint8_t>>& inputs, size_t outputBytes,
		uint32_t groupsX, const std::vector<std::vector<uint8_t>>& heapBuffers = {}) {
		static std::mutex warpMutex;
		bool isWarp = false;
		ID3D12Device* const device = TestDevice(isWarp);
		std::unique_lock<std::mutex> lock(warpMutex, std::defer_lock);
		if (isWarp) {
			lock.lock();
		}

		// Root SRVs t0..tN-1, the UAV u0, then t0's byte size as a root constant at b0 space9 (slab_gpu_test_count.hlsli):
		// root SRVs carry no size, and GetDimensions on them returns 0 on NVIDIA.
		std::vector<D3D12_ROOT_PARAMETER> parameters(inputs.size() + 2);
		for (size_t i = 0; i < inputs.size(); ++i) {
			parameters[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
			parameters[i].Descriptor.ShaderRegister = static_cast<UINT>(i);
			parameters[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
		}
		D3D12_ROOT_PARAMETER& uav = parameters[inputs.size()];
		uav.ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
		uav.Descriptor.ShaderRegister = 0;
		uav.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
		D3D12_ROOT_PARAMETER& sizes = parameters.back();
		sizes.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
		sizes.Constants = { 0, 9, 1 };
		sizes.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
		D3D12_ROOT_SIGNATURE_DESC rootDesc{ static_cast<UINT>(parameters.size()), parameters.data(), 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
		ComPtr<ID3DBlob> rootBlob;
		ComPtr<ID3DBlob> rootErrors;
		if (heapBuffers.empty()) {
			Check(D3D12SerializeRootSignature(&rootDesc, D3D_ROOT_SIGNATURE_VERSION_1, &rootBlob, &rootErrors), "root signature");
		} else {
			// The same parameters in a 1.1 signature that indexes the heap directly.
			std::vector<D3D12_ROOT_PARAMETER1> parameters1(parameters.size());
			for (size_t i = 0; i < parameters.size(); ++i) {
				parameters1[i].ParameterType = parameters[i].ParameterType;
				parameters1[i].ShaderVisibility = parameters[i].ShaderVisibility;
				if (parameters[i].ParameterType == D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) {
					parameters1[i].Constants = parameters[i].Constants;
				} else {
					parameters1[i].Descriptor = { parameters[i].Descriptor.ShaderRegister, parameters[i].Descriptor.RegisterSpace,
						D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE };
				}
			}
			D3D12_VERSIONED_ROOT_SIGNATURE_DESC versioned{};
			versioned.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
			versioned.Desc_1_1 = { static_cast<UINT>(parameters1.size()), parameters1.data(), 0, nullptr,
				D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED };
			if (FAILED(D3D12SerializeVersionedRootSignature(&versioned, &rootBlob, &rootErrors)) && rootErrors) {
				std::fprintf(stderr, "%s\n", static_cast<const char*>(rootErrors->GetBufferPointer()));
			}
			Require(rootBlob != nullptr, "the heap-indexed root signature serializes");
		}
		ComPtr<ID3D12RootSignature> root;
		Check(device->CreateRootSignature(0, rootBlob->GetBufferPointer(), rootBlob->GetBufferSize(), IID_PPV_ARGS(&root)), "root");
		D3D12_COMPUTE_PIPELINE_STATE_DESC psoDesc{};
		psoDesc.pRootSignature = root.Get();
		psoDesc.CS = { shader.data(), shader.size() };
		ComPtr<ID3D12PipelineState> pso;
		Check(device->CreateComputePipelineState(&psoDesc, IID_PPV_ARGS(&pso)), "pipeline");

		ID3D12CommandQueue* const queue = TestQueue(device);
		ComPtr<ID3D12CommandAllocator> allocator;
		Check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COMPUTE, IID_PPV_ARGS(&allocator)), "allocator");
		ComPtr<ID3D12GraphicsCommandList> list;
		Check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COMPUTE, allocator.Get(), pso.Get(), IID_PPV_ARGS(&list)), "list");

		std::vector<ComPtr<ID3D12Resource>> keep;
		std::vector<ComPtr<ID3D12Resource>> gpuInputs;
		std::vector<D3D12_RESOURCE_BARRIER> barriers;
		// BR_GPU_TESTS_GUARD=1: every input is followed by 64 KiB of 0xFF bytes (NaN as floats), so a read past an input's end
		// shows in the results on any device (root SRVs have no bounds).
		const char* guardEnv = std::getenv("BR_GPU_TESTS_GUARD");
		const size_t guard = guardEnv && guardEnv[0] == '1' ? 65536u : 0u;
		for (const auto& unguarded : inputs) {
			std::vector<uint8_t> bytes = unguarded;
			bytes.resize(unguarded.size() + guard, 0xFFu);
			auto upload = MakeBuffer(device, D3D12_HEAP_TYPE_UPLOAD, bytes.size(), D3D12_RESOURCE_STATE_GENERIC_READ);
			auto input = MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, bytes.size(), D3D12_RESOURCE_STATE_COPY_DEST);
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
		// The heap's buffers: copied like the inputs, then a structured SRV of uint4 each (at least one element).
		ComPtr<ID3D12DescriptorHeap> heap;
		if (!heapBuffers.empty()) {
			D3D12_DESCRIPTOR_HEAP_DESC heapDesc{ D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, static_cast<UINT>(heapBuffers.size()),
				D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0 };
			Check(device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&heap)), "descriptor heap");
			const UINT increment = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
			D3D12_CPU_DESCRIPTOR_HANDLE slot = heap->GetCPUDescriptorHandleForHeapStart();
			for (const auto& source : heapBuffers) {
				std::vector<uint8_t> bytes = source;
				bytes.resize(std::max<size_t>((bytes.size() + 15u) / 16u * 16u, 16u), 0u);
				auto upload = MakeBuffer(device, D3D12_HEAP_TYPE_UPLOAD, bytes.size(), D3D12_RESOURCE_STATE_GENERIC_READ);
				auto buffer = MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, bytes.size(), D3D12_RESOURCE_STATE_COPY_DEST);
				void* mapped = nullptr;
				Check(upload->Map(0, nullptr, &mapped), "map upload");
				std::memcpy(mapped, bytes.data(), bytes.size());
				upload->Unmap(0, nullptr);
				list->CopyBufferRegion(buffer.Get(), 0, upload.Get(), 0, bytes.size());
				D3D12_RESOURCE_BARRIER barrier{};
				barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
				barrier.Transition.pResource = buffer.Get();
				barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
				barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
				barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
				barriers.push_back(barrier);
				D3D12_SHADER_RESOURCE_VIEW_DESC view{};
				view.Format = DXGI_FORMAT_UNKNOWN;
				view.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
				view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
				view.Buffer.NumElements = static_cast<UINT>(bytes.size() / 16u);
				view.Buffer.StructureByteStride = 16u;
				device->CreateShaderResourceView(buffer.Get(), &view, slot);
				slot.ptr += increment;
				keep.push_back(upload);
				keep.push_back(buffer);
			}
		}
		auto output = MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, outputBytes, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
			D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
		auto readback = MakeBuffer(device, D3D12_HEAP_TYPE_READBACK, outputBytes, D3D12_RESOURCE_STATE_COPY_DEST);
		list->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
		if (heap) {
			ID3D12DescriptorHeap* heaps[] = { heap.Get() };
			list->SetDescriptorHeaps(1, heaps);
		}
		list->SetComputeRootSignature(root.Get());
		// Root SRV/UAV views of structured buffers: the shader reads the element count from the stride it declares.
		for (size_t i = 0; i < gpuInputs.size(); ++i) {
			list->SetComputeRootShaderResourceView(static_cast<UINT>(i), gpuInputs[i]->GetGPUVirtualAddress());
		}
		list->SetComputeRootUnorderedAccessView(static_cast<UINT>(gpuInputs.size()), output->GetGPUVirtualAddress());
		list->SetComputeRoot32BitConstant(static_cast<UINT>(gpuInputs.size() + 1), inputs.empty() ? 0u : static_cast<UINT>(inputs[0].size()), 0);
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
			std::fputs(isWarp ? "WARP dispatch did not finish within 45 s\n" : "GPU dispatch did not finish within 45 s\n", stderr);
			std::fflush(stderr);
			std::_Exit(1);
		}
		CloseHandle(event);
		Check(device->GetDeviceRemovedReason(), "device removed");
		if (ComPtr<ID3D12InfoQueue> info; SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&info)))) {
			for (UINT64 i = 0; i < info->GetNumStoredMessages(); ++i) {
				SIZE_T size = 0;
				info->GetMessage(i, nullptr, &size);
				std::vector<uint8_t> storage(size);
				auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
				if (SUCCEEDED(info->GetMessage(i, message, &size))) {
					std::fprintf(stderr, "D3D12: %s\n", message->pDescription);
				}
			}
			info->ClearStoredMessages();
		}

		std::vector<uint8_t> values(outputBytes);
		void* mapped = nullptr;
		Check(readback->Map(0, nullptr, &mapped), "map readback");
		std::memcpy(values.data(), mapped, outputBytes);
		readback->Unmap(0, nullptr);
		return values;
	}

} // namespace slab_gpu_test
