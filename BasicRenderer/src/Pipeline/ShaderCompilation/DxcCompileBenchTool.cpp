// DxcCompileBench <final.hlsl> <entry> <target> <threads> <copies> [shared|own] [tbb|crt] [-- extra dxc args]: compiles one
// already-preprocessed source <copies> times on <threads> threads inside one process, as the preprocess does (PSOManager: one
// IDxcCompiler for every thread, on tbbmalloc), and prints the wall time and per-compile times. "own" gives each thread its own
// compiler instance; "crt" uses DXC's default allocator. For comparing in-process scaling with separate dxc.exe processes
// (scripts/material_program_compile_time.py).
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <wrl/client.h>
#include "ThirdParty/DirectX/dxcapi.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {
class TbbMalloc final : public IMalloc {
public:
	bool Load() {
		HMODULE module = LoadLibraryW(L"tbbmalloc.dll");
		if (!module) return false;
		alloc_ = reinterpret_cast<void* (*)(size_t)>(GetProcAddress(module, "scalable_malloc"));
		free_ = reinterpret_cast<void (*)(void*)>(GetProcAddress(module, "scalable_free"));
		realloc_ = reinterpret_cast<void* (*)(void*, size_t)>(GetProcAddress(module, "scalable_realloc"));
		size_ = reinterpret_cast<size_t (*)(void*)>(GetProcAddress(module, "scalable_msize"));
		return alloc_ && free_ && realloc_ && size_;
	}
	HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override {
		if (riid == __uuidof(IUnknown) || riid == __uuidof(IMalloc)) { *object = static_cast<IMalloc*>(this); return S_OK; }
		*object = nullptr;
		return E_NOINTERFACE;
	}
	ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
	ULONG STDMETHODCALLTYPE Release() override { return 1; }
	void* STDMETHODCALLTYPE Alloc(SIZE_T size) override { return alloc_(size); }
	void* STDMETHODCALLTYPE Realloc(void* block, SIZE_T size) override { return realloc_(block, size); }
	void STDMETHODCALLTYPE Free(void* block) override { free_(block); }
	SIZE_T STDMETHODCALLTYPE GetSize(void* block) override { return block ? size_(block) : static_cast<SIZE_T>(-1); }
	int STDMETHODCALLTYPE DidAlloc(void*) override { return -1; }
	void STDMETHODCALLTYPE HeapMinimize() override {}
private:
	void* (*alloc_)(size_t) = nullptr;
	void (*free_)(void*) = nullptr;
	void* (*realloc_)(void*, size_t) = nullptr;
	size_t (*size_)(void*) = nullptr;
};
} // namespace

int main(int argc, char** argv)
{
	if (argc < 6) {
		std::fprintf(stderr, "usage: DxcCompileBench <final.hlsl> <entry> <target> <threads> <copies> [shared|own] [tbb|crt] [-- dxc args]\n");
		return 2;
	}
	std::ifstream in(argv[1], std::ios::binary);
	const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	const std::wstring entry(argv[2], argv[2] + std::strlen(argv[2])), target(argv[3], argv[3] + std::strlen(argv[3]));
	const int threads = std::atoi(argv[4]), copies = std::atoi(argv[5]);
	const bool shared = argc <= 6 || std::strcmp(argv[6], "own") != 0;
	const bool tbb = argc <= 7 || std::strcmp(argv[7], "crt") != 0;
	std::vector<std::wstring> extra;
	for (int i = 8; i < argc; ++i) {
		if (std::strcmp(argv[i], "--") == 0) continue;
		extra.emplace_back(argv[i], argv[i] + std::strlen(argv[i]));
	}

	HMODULE dxc = LoadLibraryW(L"dxcompiler.dll");
	if (!dxc) { std::fprintf(stderr, "no dxcompiler.dll\n"); return 2; }
	auto create = reinterpret_cast<DxcCreateInstanceProc>(GetProcAddress(dxc, "DxcCreateInstance"));
	auto create2 = reinterpret_cast<DxcCreateInstance2Proc>(GetProcAddress(dxc, "DxcCreateInstance2"));
	static TbbMalloc malloc;
	const bool useTbb = tbb && malloc.Load() && create2;
	auto makeCompiler = [&]() {
		ComPtr<IDxcCompiler3> compiler;
		if (useTbb) create2(&malloc, CLSID_DxcCompiler, IID_PPV_ARGS(&compiler));
		else create(CLSID_DxcCompiler, IID_PPV_ARGS(&compiler));
		return compiler;
	};
	ComPtr<IDxcCompiler3> one = makeCompiler();

	std::vector<double> times(copies);
	std::atomic<int> next{ 0 }, failed{ 0 };
	const auto start = std::chrono::steady_clock::now();
	std::vector<std::thread> pool;
	for (int t = 0; t < threads; ++t) {
		pool.emplace_back([&] {
			ComPtr<IDxcCompiler3> compiler = shared ? one : makeCompiler();
			for (int i; (i = next.fetch_add(1)) < copies;) {
				std::vector<LPCWSTR> args{ L"-E", entry.c_str(), L"-T", target.c_str(), L"-WX" };
				for (const auto& a : extra) args.push_back(a.c_str());
				const DxcBuffer buffer{ text.data(), text.size(), DXC_CP_UTF8 };
				const auto begin = std::chrono::steady_clock::now();
				ComPtr<IDxcResult> result;
				HRESULT status = E_FAIL;
				if (SUCCEEDED(compiler->Compile(&buffer, args.data(), static_cast<UINT32>(args.size()), nullptr, IID_PPV_ARGS(&result))))
					result->GetStatus(&status);
				if (FAILED(status)) failed.fetch_add(1);
				times[i] = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
			}
		});
	}
	for (auto& thread : pool) thread.join();
	const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
	std::sort(times.begin(), times.end());
	double sum = 0;
	for (double t : times) sum += t;
	std::printf("threads=%d copies=%d %s %s wall=%.1fs per-compile min=%.1f mean=%.1f max=%.1f throughput=%.1f/min failed=%d\n", threads,
		copies, shared ? "shared" : "own", useTbb ? "tbb" : "crt", wall, times.front(), sum / copies, times.back(), copies / wall * 60.0,
		failed.load());
	return failed.load() ? 1 : 0;
}
