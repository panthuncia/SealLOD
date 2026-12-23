#include <BasicRenderer/Runtime/ProcessEnd.h>

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string_view>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

#include <spdlog/spdlog.h>
#include <tracy/Tracy.hpp>

#include "Assets/Textures/Cache/ProcessedTextureCache.h"

namespace br::runtime {

namespace {

constexpr bool kCheckedBuild =
#if !defined(NDEBUG) || defined(__SANITIZE_ADDRESS__)
    true;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
    true;
#else
    false;
#endif
#else
    false;
#endif

} // namespace

int EndProcess(int exitCode)
{
    const char* fullExit = std::getenv("BR_FULL_PROCESS_EXIT");
    if (kCheckedBuild || TracyIsConnected || (fullExit && std::string_view(fullExit) == "1")) return exitCode;
#ifdef _WIN32
    processed_texture_cache::SaveHeaderIndex();
    spdlog::info("Ending the process with exit code {}", exitCode);
    spdlog::apply_all([](const std::shared_ptr<spdlog::logger>& logger) { logger->flush(); });
    std::fflush(nullptr);
    // Not ExitProcess: it runs the DLLs' detach code, the driver's among it, after killing the threads that code may wait for.
    TerminateProcess(GetCurrentProcess(), static_cast<UINT>(exitCode));
#endif
    return exitCode;
}

} // namespace br::runtime
