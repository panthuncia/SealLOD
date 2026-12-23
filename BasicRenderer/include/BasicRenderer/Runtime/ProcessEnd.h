#pragma once

namespace br::runtime {

// Ends the process with exitCode: an application's last statement, once Renderer::Cleanup has returned and its reports and
// databases are closed. What the application's locals and the static destructors would still write is written here (the
// processed texture index; the application saves its own first) and every log is flushed.
//
// D3D12 waits in the device's last release for the NVIDIA driver's background shader compiles, up to 24 s after a load that was
// cut short. That release comes after Cleanup, with the last handle that shares the device.
//
// Returns exitCode without ending the process, for the caller to return from main, where the ordinary exit matters: a debug or
// AddressSanitizer build (they check what static destruction leaves), a Tracy profiler that is connected (its destructor sends
// the rest of the trace), and BR_FULL_PROCESS_EXIT=1. The live-object report runs in Cleanup, so it does not depend on this.
int EndProcess(int exitCode);

} // namespace br::runtime
