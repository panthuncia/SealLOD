#pragma once
// Shared by the bruse review tests (BasicRenderer's use of its libraries, 2026-12-26).
// Exit codes: 0 pass, 1 the bug is there, 2 the setup or a control is broken, 77 skipped.
#include <cstdio>
#include <exception>

namespace bruse {
inline constexpr int kPass = 0, kBug = 1, kBroken = 2, kSkip = 77;

// A control: something that must hold for the check after it to mean anything.
inline bool Control(bool holds, const char* what) {
	std::printf(holds ? "CONTROL ok: %s\n" : "CONTROL BROKEN: %s\n", what);
	std::fflush(stdout);
	return holds;
}

inline int Run(int (*test)()) {
	try {
		const int result = test();
		if (result == kPass) std::printf("PASS\n");
		return result;
	} catch (const std::exception& e) {
		std::printf("CONTROL BROKEN: exception: %s\n", e.what());
	} catch (...) {
		std::printf("CONTROL BROKEN: unknown exception\n");
	}
	return kBroken;
}
}
