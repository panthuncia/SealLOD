#pragma once

#include <Windows.h>
#include <objidl.h>

namespace br {

// DXC's allocator (DxcCreateInstance2). DXC routes every allocation of a call (LLVM's included) through its instance's
// IMalloc; the default is the process heap, whose lock serialized concurrent compiles: in the demo preprocess 22 compiles
// in flight kept about 8 of 24 cores busy, the rest waiting in RtlEnterCriticalSection under RtlFreeHeap and
// RtlAllocateHeap. oneTBB's scalable allocator (tbbmalloc.dll, beside the renderer and SARP's host) has per-thread pools
// and frees across threads. 65 dumped preprocess compiles on 22 threads: 79-85 s on the process heap, 49 s on it, with
// byte-identical DXIL (per-thread HeapCreate heaps: 55 s). Without tbbmalloc.dll DXC keeps its default.
class DxcScalableMalloc final : public IMalloc {
public:
    // Null when tbbmalloc.dll or one of its entry points is missing.
    static DxcScalableMalloc* Instance() {
        static DxcScalableMalloc instance;
        return instance.m_alloc && instance.m_free && instance.m_realloc && instance.m_size ? &instance : nullptr;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override {
        if (!object) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IMalloc)) {
            *object = static_cast<IMalloc*>(this);
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }  // static lifetime
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    void* STDMETHODCALLTYPE Alloc(SIZE_T size) override { return m_alloc(size); }
    void* STDMETHODCALLTYPE Realloc(void* block, SIZE_T size) override { return m_realloc(block, size); }
    void STDMETHODCALLTYPE Free(void* block) override { m_free(block); }
    SIZE_T STDMETHODCALLTYPE GetSize(void* block) override { return block ? m_size(block) : static_cast<SIZE_T>(-1); }
    int STDMETHODCALLTYPE DidAlloc(void*) override { return -1; }
    void STDMETHODCALLTYPE HeapMinimize() override {}
private:
    DxcScalableMalloc() {
        // Pinned: DXC objects made with it can outlive any one owner.
        HMODULE module = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN, L"tbbmalloc.dll", &module)) {
            module = LoadLibraryW(L"tbbmalloc.dll");
            if (module) GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN, L"tbbmalloc.dll", &module);
        }
        if (!module) return;
        m_alloc = reinterpret_cast<void* (*)(size_t)>(GetProcAddress(module, "scalable_malloc"));
        m_free = reinterpret_cast<void (*)(void*)>(GetProcAddress(module, "scalable_free"));
        m_realloc = reinterpret_cast<void* (*)(void*, size_t)>(GetProcAddress(module, "scalable_realloc"));
        m_size = reinterpret_cast<size_t (*)(void*)>(GetProcAddress(module, "scalable_msize"));
    }
    void* (*m_alloc)(size_t) = nullptr;
    void (*m_free)(void*) = nullptr;
    void* (*m_realloc)(void*, size_t) = nullptr;
    size_t (*m_size)(void*) = nullptr;
};

} // namespace br
