// Shared by the pfiles_ tests (review round 4: damaged stored files). Include in one .cpp per program: it replaces operator new.
//
// A program names suites. A suite makes valid files, checks controls, then lists cases: a damaged file each, and what must hold
// when it is read. Every suite runs in a child process, so a crash or a hang costs one case: the parent notes it and starts another child at
// the next case. The child has a memory limit and no error dialogs, and its operator new notes the largest request of each case.
//
//   program [seed] [count]     count: random cases of each kind (default 300). PFILES_VERBOSE=1 keeps the children's own output.
//
// Exit codes: 0 pass, 1 a property fails, 2 a control or the setup is broken, 77 skipped. CPU only.
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <shellapi.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <new>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace pfiles {
namespace fs = std::filesystem;
using Bytes = std::vector<std::uint8_t>;

inline constexpr int kPass = 0, kBug = 1, kBroken = 2, kSkipped = 77;

// ---- What a child tells its parent ----

struct Shared {
	std::atomic<std::uint32_t> state; // 0 preparing, 1 running cases, 2 finished, 3 broken control, 4 skipped
	std::atomic<std::uint32_t> beat;
	std::atomic<std::uint32_t> current, total, checked;
	std::atomic<std::uint32_t> logged;
	char what[512]; // the current case
	char crash[256];
	char log[60000];
};


inline Shared* g_shared = nullptr;

inline void Log(char kind, const std::string& text)
{
	if (!g_shared) return;
	const std::uint32_t at = g_shared->logged.load();
	const std::size_t length = (std::min)(text.size(), std::size_t(700));
	if (at + length + 3 > sizeof(g_shared->log)) return;
	g_shared->log[at] = kind;
	std::memcpy(g_shared->log + at + 1, text.data(), length);
	for (std::size_t i = 0; i < length; ++i)
		if (g_shared->log[at + 1 + i] == '\n' || static_cast<unsigned char>(g_shared->log[at + 1 + i]) < 0x20) g_shared->log[at + 1 + i] = ' ';
	g_shared->log[at + 1 + length] = '\n';
	g_shared->logged.store(at + static_cast<std::uint32_t>(length) + 2);
}

// ---- Memory requests ----

inline std::atomic<std::size_t> g_largestRequest{ 0 };
inline std::atomic<std::size_t> g_refuseAbove{ ~std::size_t(0) }; // larger requests throw std::bad_alloc, as a machine without the memory would

inline void* Allocate(std::size_t size)
{
	std::size_t largest = g_largestRequest.load(std::memory_order_relaxed);
	while (size > largest && !g_largestRequest.compare_exchange_weak(largest, size, std::memory_order_relaxed)) {}
	if (size > g_refuseAbove.load(std::memory_order_relaxed)) throw std::bad_alloc();
	if (void* memory = std::malloc(size ? size : 1)) return memory;
	throw std::bad_alloc();
}

// ---- Random numbers (splitmix64) ----

struct Random {
	std::uint64_t state = 0;
	explicit Random(std::uint64_t seed) : state(seed * 0x9E3779B97F4A7C15ull + 0x1234567ull) {}
	std::uint64_t Next()
	{
		std::uint64_t z = (state += 0x9E3779B97F4A7C15ull);
		z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
		z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
		return z ^ (z >> 31);
	}
	std::uint64_t Below(std::uint64_t end) { return end ? Next() % end : 0; }
	std::uint64_t Between(std::uint64_t low, std::uint64_t high) { return low + Below(high - low + 1); }
	bool Chance(std::uint32_t percent) { return Below(100) < percent; }
	float Unit() { return static_cast<float>(Below(1u << 24)) / static_cast<float>(1u << 24); }
	Bytes Data(std::size_t size)
	{
		Bytes bytes(size);
		for (auto& byte : bytes) byte = static_cast<std::uint8_t>(Next() >> 24);
		return bytes;
	}
	std::string Name(std::size_t longest)
	{
		std::string text(Below(longest + 1), 'a');
		for (auto& c : text) c = static_cast<char>('a' + Below(26));
		return text;
	}
};

// ---- Files ----

inline Bytes ReadFile(const fs::path& path)
{
	std::ifstream in(path, std::ios::binary | std::ios::ate);
	if (!in) return {};
	Bytes bytes(static_cast<std::size_t>(in.tellg()));
	in.seekg(0);
	in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
	return bytes;
}

inline bool WriteFile(const fs::path& path, const Bytes& bytes)
{
	std::error_code ec;
	fs::create_directories(path.parent_path(), ec);
	std::ofstream out(path, std::ios::binary | std::ios::trunc);
	out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
	out.flush();
	return bool(out);
}

template<class T>
void Put(Bytes& bytes, const T& value)
{
	const auto* data = reinterpret_cast<const std::uint8_t*>(&value);
	bytes.insert(bytes.end(), data, data + sizeof(T));
}
inline void PutText(Bytes& bytes, std::string_view text) { bytes.insert(bytes.end(), text.begin(), text.end()); }

template<class T>
void Patch(Bytes& bytes, std::size_t at, const T& value)
{
	if (at + sizeof(T) <= bytes.size()) std::memcpy(bytes.data() + at, &value, sizeof(T));
}

template<class T>
T Peek(const Bytes& bytes, std::size_t at)
{
	T value{};
	if (at + sizeof(T) <= bytes.size()) std::memcpy(&value, bytes.data() + at, sizeof(T));
	return value;
}

inline std::string Format(const char* format, ...)
{
	char text[900];
	va_list arguments;
	va_start(arguments, format);
	std::vsnprintf(text, sizeof(text), format, arguments);
	va_end(arguments);
	return text;
}

// ---- Damage ----

struct Damage {
	enum class Type { Truncate, Flip, Field32, Field64, Extend } type = Type::Truncate;
	std::size_t at = 0;
	std::uint64_t value = 0;

	Bytes Apply(Bytes bytes) const
	{
		switch (type) {
		case Type::Truncate: bytes.resize((std::min)(at, bytes.size())); break;
		case Type::Flip: if (at < bytes.size()) bytes[at] ^= static_cast<std::uint8_t>(value); break;
		case Type::Field32: Patch(bytes, at, static_cast<std::uint32_t>(value)); break;
		case Type::Field64: Patch(bytes, at, value); break;
		case Type::Extend: bytes.resize(bytes.size() + at, static_cast<std::uint8_t>(value)); break;
		}
		return bytes;
	}
	std::string Text() const
	{
		switch (type) {
		case Type::Truncate: return Format("cut to %zu bytes", at);
		case Type::Flip: return Format("byte %zu ^= 0x%02x", at, static_cast<unsigned>(value));
		case Type::Field32: return Format("u32 at %zu = 0x%08x", at, static_cast<unsigned>(value));
		case Type::Field64: return Format("u64 at %zu = 0x%016llx", at, static_cast<unsigned long long>(value));
		default: return Format("%zu bytes 0x%02x appended", at, static_cast<unsigned>(value));
		}
	}
};

// Damages of a file of the given size: every length and every byte while there are at most `count` of them, otherwise the
// head and the tail in full and random places between. `head`: the bytes whose fields all get huge values.
inline std::vector<Damage> PlanDamage(std::size_t size, std::size_t head, std::uint32_t count, Random& random)
{
	using Type = Damage::Type;
	std::vector<Damage> plan;
	static constexpr std::uint64_t k32[] = { 0xFFFFFFFFu, 0x7FFFFFFFu, 0x80000000u, 0x10000000u, 0x01000000u, 0u };
	static constexpr std::uint64_t k64[] = { ~0ull, 1ull << 63, 1ull << 61, (1ull << 32) + 1, 0xFFFFFFFFFFFFFFF0ull, 0x0000000010000000ull };
	head = (std::min)(head, size);
	for (std::size_t at = 0; at + 4 <= head; at += 4) {
		for (const auto value : k32) plan.push_back({ Type::Field32, at, value });
		if (at + 8 <= size) for (const auto value : k64) plan.push_back({ Type::Field64, at, value });
	}
	std::set<std::size_t> lengths;
	if (size <= count) for (std::size_t length = 0; length < size; ++length) lengths.insert(length);
	else {
		for (std::size_t length = 0; length < (std::min)(size, std::size_t(64)); ++length) lengths.insert(length), lengths.insert(size - 1 - length);
		for (std::size_t power = 128; power < size; power *= 2) lengths.insert({ power - 1, power, (std::min)(power + 1, size - 1) });
		for (std::uint32_t i = 0; i < count; ++i) lengths.insert(random.Below(size));
	}
	for (const auto length : lengths) plan.push_back({ Type::Truncate, length, 0 });
	std::set<std::size_t> places;
	if (size <= count) for (std::size_t at = 0; at < size; ++at) places.insert(at);
	else {
		for (std::size_t at = 0; at < (std::min)(size, (std::max)(head, std::size_t(64))); ++at) places.insert(at);
		for (std::size_t back = 1; back <= 32; ++back) places.insert(size - back);
		for (std::uint32_t i = 0; i < count; ++i) places.insert(random.Below(size));
	}
	for (const auto at : places) plan.push_back({ Type::Flip, at, 1ull << random.Below(8) });
	if (size > head) {
		for (std::uint32_t i = 0; i < count; ++i) {
			const bool wide = random.Chance(50);
			const std::size_t at = head + random.Below(size - head);
			plan.push_back({ wide ? Type::Field64 : Type::Field32, at, wide ? k64[random.Below(std::size(k64))] : k32[random.Below(std::size(k32))] });
		}
	}
	plan.push_back({ Type::Extend, 1, 0 });
	plan.push_back({ Type::Extend, 4096, 0xCC });
	return plan;
}

// ---- Suites ----

struct Case {
	std::string what;
	std::size_t inputBytes = 0;         // the damaged file's size: how much memory reading it may ask for
	std::function<std::string()> check; // empty: the property holds; otherwise what was got instead
	std::size_t allocationLimit = 0;    // 0: 64 MiB or 64 times the input
};

struct Context {
	fs::path root; // this child's own folder
	std::uint64_t seed = 1;
	std::uint32_t count = 300;
	Random random{ 1 };
	std::vector<Case> cases;
	bool broken = false, skipped = false;

	bool Control(bool holds, const std::string& what)
	{
		Log('N', (holds ? "CONTROL ok: " : "CONTROL BROKEN: ") + what);
		if (!holds) broken = true;
		return holds;
	}
	// Said in the log: something this suite leaves out, and why. The rest of the suite runs.
	void Note(const std::string& what) { Log('N', "NOTE: " + what); }
	void Skip(const std::string& why)
	{
		Log('N', "SKIPPED: " + why);
		skipped = true;
	}
	void Add(std::string what, std::size_t inputBytes, std::function<std::string()> check, std::size_t allocationLimit = 0)
	{
		cases.push_back({ std::move(what), inputBytes, std::move(check), allocationLimit });
	}
	// One case per damage of `valid`: read(damaged bytes, the damage) says what is wrong, or nothing. `valid` is copied once.
	void AddDamaged(const std::string& name, const Bytes& valid, std::size_t head, std::function<std::string(const Bytes&, const Damage&)> read)
	{
		const auto file = std::make_shared<const Bytes>(valid);
		const auto shared = std::make_shared<const std::function<std::string(const Bytes&, const Damage&)>>(std::move(read));
		for (const Damage& damage : PlanDamage(valid.size(), head, count, random))
			Add(name + Format(" (%zu bytes), ", valid.size()) + damage.Text(), valid.size(), [file, shared, damage] { return (*shared)(damage.Apply(*file), damage); });
	}
};

struct Suite {
	const char* name;
	std::function<void(Context&)> prepare; // makes the valid files, checks controls, adds cases
};

inline LONG WINAPI NoteCrash(EXCEPTION_POINTERS* info)
{
	if (g_shared && info && info->ExceptionRecord && info->ExceptionRecord->ExceptionCode != EXCEPTION_STACK_OVERFLOW) {
		const auto* record = info->ExceptionRecord;
		HMODULE module = nullptr;
		GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			reinterpret_cast<LPCWSTR>(record->ExceptionAddress), &module);
		char name[MAX_PATH] = "?";
		if (module) GetModuleFileNameA(module, name, MAX_PATH);
		const char* file = std::strrchr(name, '\\');
		std::snprintf(g_shared->crash, sizeof(g_shared->crash), "at %.80s+0x%llx, %s address 0x%llx", file ? file + 1 : name,
			static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(record->ExceptionAddress) - reinterpret_cast<std::uintptr_t>(module)),
			record->NumberParameters > 1 && record->ExceptionInformation[0] ? "writing" : "reading",
			static_cast<unsigned long long>(record->NumberParameters > 1 ? record->ExceptionInformation[1] : 0));
	}
	TerminateProcess(GetCurrentProcess(), info && info->ExceptionRecord ? info->ExceptionRecord->ExceptionCode : 0xDEADu);
	return EXCEPTION_EXECUTE_HANDLER;
}

[[noreturn]] inline void NoteTerminate()
{
	std::string text = "std::terminate";
	try {
		if (const auto current = std::current_exception()) std::rethrow_exception(current);
	} catch (const std::exception& error) {
		text += std::string(", exception ") + error.what();
	} catch (...) {
	}
	if (g_shared) std::snprintf(g_shared->crash, sizeof(g_shared->crash), "%.250s", text.c_str());
	TerminateProcess(GetCurrentProcess(), 0xE0000001u);
	for (;;) {}
}

inline void NoDialogs()
{
	SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
	_set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
	_set_error_mode(_OUT_TO_STDERR);
}

inline int RunChild(const std::vector<Suite>& suites, wchar_t** argv)
{
	NoDialogs();
	SetUnhandledExceptionFilter(NoteCrash);
	std::set_terminate(NoteTerminate);
	_set_invalid_parameter_handler([](const wchar_t*, const wchar_t*, const wchar_t*, unsigned, std::uintptr_t) {
		if (g_shared) std::snprintf(g_shared->crash, sizeof(g_shared->crash), "invalid parameter in the C runtime");
		TerminateProcess(GetCurrentProcess(), 0xE0000002u);
	});
	const std::size_t suite = std::wcstoull(argv[2], nullptr, 10);
	const std::uint32_t start = static_cast<std::uint32_t>(std::wcstoul(argv[3], nullptr, 10));
	const HANDLE mapping = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, argv[4]);
	if (!mapping || suite >= suites.size()) return kBroken;
	g_shared = static_cast<Shared*>(MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Shared)));
	if (!g_shared) return kBroken;
	Context context;
	context.seed = std::wcstoull(argv[5], nullptr, 10);
	context.count = static_cast<std::uint32_t>(std::wcstoul(argv[6], nullptr, 10));
	const ULONGLONG deadline = GetTickCount64() + std::wcstoull(argv[7], nullptr, 10);
	context.root = argv[8];
	context.random = Random(context.seed * 1000 + suite);
	try {
		suites[suite].prepare(context);
	} catch (const std::exception& error) {
		context.Control(false, std::string("the setup threw ") + error.what());
	}
	std::fflush(nullptr);
	if (context.broken || context.skipped) {
		g_shared->state = context.broken ? 3u : 4u;
		TerminateProcess(GetCurrentProcess(), 0);
	}
	g_shared->total = static_cast<std::uint32_t>(context.cases.size());
	g_shared->state = 1;
	for (std::uint32_t i = start; i < context.cases.size() && GetTickCount64() < deadline; ++i) {
		const Case& test = context.cases[i];
		std::snprintf(g_shared->what, sizeof(g_shared->what), "%s", test.what.c_str());
		g_shared->current = i;
		++g_shared->beat;
		const std::size_t limit = test.allocationLimit ? test.allocationLimit : (std::max)(std::size_t(64) << 20, test.inputBytes * 64);
		g_largestRequest = 0;
		g_refuseAbove = (std::max)(limit, std::size_t(512) << 20);
		std::string got;
		char kind = 'W';
		try {
			got = test.check();
		} catch (const std::exception& error) {
			got = std::string("the exception ") + error.what();
			kind = 'T';
		}
		g_refuseAbove = ~std::size_t(0);
		const std::size_t largest = g_largestRequest;
		const std::string where = Format("case %u: ", i) + test.what;
		if (!got.empty()) Log(kind, where + "; got " + got);
		if (largest > limit) Log('H', where + Format("; got a request for %llu MiB", static_cast<unsigned long long>(largest >> 20)));
		++g_shared->checked;
	}
	g_shared->state = 2;
	std::fflush(nullptr);
	TerminateProcess(GetCurrentProcess(), 0); // skips the libraries' shutdown, which is not under test
	return 0;
}

inline int RunSuite(const std::vector<Suite>& suites, std::size_t index, const wchar_t* self, std::uint64_t seed, std::uint32_t count,
	const fs::path& root, ULONGLONG milliseconds)
{
	constexpr int kRestarts = 10, kHangs = 2;
	constexpr ULONGLONG kCaseLimit = 6000, kSetupLimit = 40000;
	const bool verbose = std::getenv("PFILES_VERBOSE") != nullptr;
	std::map<char, int> counts;
	std::vector<std::string> notes, lines;
	const auto report = [&](char kind, const std::string& text) {
		if (++counts[kind] <= 4) lines.push_back(text);
	};
	std::uint32_t start = 0, total = 0, checked = 0;
	int crashes = 0, hangs = 0;
	bool broken = false, skipped = false;
	const ULONGLONG deadline = GetTickCount64() + milliseconds;
	for (int run = 0; ; ++run) {
		wchar_t name[96];
		std::swprintf(name, 96, L"Local\\pfiles_%lu_%zu_%d", GetCurrentProcessId(), index, run);
		const HANDLE mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(Shared), name);
		auto* shared = mapping ? static_cast<Shared*>(MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Shared))) : nullptr;
		const HANDLE job = CreateJobObjectW(nullptr, nullptr);
		JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
		limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_PROCESS_MEMORY;
		limits.ProcessMemoryLimit = std::size_t(6) << 30;
		if (job) SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));

		const fs::path folder = root / (std::to_string(index) + "_" + std::to_string(run));
		std::error_code ec;
		fs::create_directories(folder, ec);
		const ULONGLONG now = GetTickCount64();
		std::wstring command = L"\"" + std::wstring(self) + L"\" --pfiles-child " + std::to_wstring(index) + L" " + std::to_wstring(start) + L" " + name +
			L" " + std::to_wstring(seed) + L" " + std::to_wstring(count) + L" " + std::to_wstring(deadline > now ? deadline - now : 0) + L" \"" +
			folder.wstring() + L"\"";
		SECURITY_ATTRIBUTES inherit{ sizeof(inherit), nullptr, TRUE };
		const HANDLE null = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0, nullptr);
		STARTUPINFOW startup{};
		startup.cb = sizeof(startup);
		startup.dwFlags = STARTF_USESTDHANDLES;
		startup.hStdInput = null;
		startup.hStdOutput = verbose ? GetStdHandle(STD_OUTPUT_HANDLE) : null;
		startup.hStdError = verbose ? GetStdHandle(STD_ERROR_HANDLE) : null;
		PROCESS_INFORMATION process{};
		const bool started = shared && job && CreateProcessW(self, command.data(), nullptr, nullptr, TRUE, CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr,
			nullptr, &startup, &process);
		bool again = false;
		if (!started) {
			notes.push_back("CONTROL BROKEN: the child process did not start");
			broken = true;
		} else {
			AssignProcessToJobObject(job, process.hProcess);
			ResumeThread(process.hThread);
			std::uint32_t beat = 0;
			ULONGLONG since = GetTickCount64();
			bool hung = false;
			while (WaitForSingleObject(process.hProcess, 100) == WAIT_TIMEOUT) {
				if (shared->beat != beat || shared->state == 2) {
					beat = shared->beat;
					since = GetTickCount64();
				}
				if (GetTickCount64() - since > (shared->state == 0 ? kSetupLimit : kCaseLimit)) {
					hung = true;
					TerminateProcess(process.hProcess, 0xE0000003u);
					WaitForSingleObject(process.hProcess, 5000);
					break;
				}
			}
			DWORD exitCode = 0;
			GetExitCodeProcess(process.hProcess, &exitCode);
			const std::uint32_t state = shared->state;
			if (state != 0) total = (std::max)(total, shared->total.load());
			checked += shared->checked;
			const std::string_view log(shared->log, shared->logged);
			for (std::size_t at = 0; at < log.size();) {
				const std::size_t end = log.find('\n', at);
				const std::string text(log.substr(at + 1, end - at - 1));
				if (log[at] == 'N') { if (run == 0) notes.push_back(text); }
				else report(log[at], text);
				at = end + 1;
			}
			if (state == 3) broken = true;
			else if (state == 4) skipped = true;
			else if (state == 0) {
				notes.push_back(Format("CONTROL BROKEN: the setup %s (exit code 0x%08lx) %s", hung ? "hung" : "crashed", exitCode, shared->crash));
				broken = true;
			} else if (state == 1) {
				const std::string where = Format("case %u: ", shared->current.load()) + shared->what;
				if (hung) {
					report('h', where + Format("; got no answer in %llu s (a hang)", kCaseLimit / 1000));
					++hangs;
				} else {
					report('C', where + Format("; got a crash, exit code 0x%08lx %s", exitCode, shared->crash));
					++crashes;
				}
				start = shared->current + 1;
				again = crashes < kRestarts && hangs < kHangs && start < total && GetTickCount64() < deadline;
			}
			CloseHandle(process.hThread);
			CloseHandle(process.hProcess);
		}
		if (null != INVALID_HANDLE_VALUE) CloseHandle(null);
		if (job) CloseHandle(job);
		if (shared) UnmapViewOfFile(shared);
		if (mapping) CloseHandle(mapping);
		fs::remove_all(folder, ec);
		if (!again) break;
	}
	for (const auto& note : notes) std::printf("[%s] %s\n", suites[index].name, note.c_str());
	for (const auto& line : lines) std::printf("BUG pfiles %s: expected a refusal or the right data, seed %llu, %s\n", suites[index].name,
		static_cast<unsigned long long>(seed), line.c_str());
	int bugs = 0;
	for (const auto& [kind, number] : counts) bugs += number;
	std::printf("[%s] %u of %u cases read; %d wrong, %d huge requests, %d exceptions, %d crashes, %d hangs\n", suites[index].name, checked, total,
		counts['W'], counts['H'], counts['T'], crashes, hangs);
	std::fflush(stdout);
	return broken ? kBroken : bugs ? kBug : skipped ? kSkipped : kPass;
}

// Call from main. `seconds`: the time all suites share.
inline int Main(const char* program, const std::vector<Suite>& suites, double seconds = 16.0)
{
	int argc = 0;
	wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
	if (argc >= 9 && std::wstring_view(argv[1]) == L"--pfiles-child") return RunChild(suites, argv);
	NoDialogs();
	const std::uint64_t seed = argc > 1 ? std::wcstoull(argv[1], nullptr, 10) : 1;
	const std::uint32_t count = argc > 2 ? static_cast<std::uint32_t>(std::wcstoul(argv[2], nullptr, 10)) : 300;
	std::vector<wchar_t> self(32768);
	GetModuleFileNameW(nullptr, self.data(), static_cast<DWORD>(self.size()));
	const fs::path root = fs::temp_directory_path() / (std::string(program) + "_" + std::to_string(GetCurrentProcessId()));
	bool broken = false, bug = false, passed = false;
	for (std::size_t i = 0; i < suites.size(); ++i) {
		const int result = RunSuite(suites, i, self.data(), seed, count, root, static_cast<ULONGLONG>(seconds * 1000.0 / static_cast<double>(suites.size())));
		broken |= result == kBroken;
		bug |= result == kBug;
		passed |= result == kPass;
	}
	std::error_code ec;
	fs::remove_all(root, ec);
	return broken ? kBroken : bug ? kBug : passed ? kPass : kSkipped;
}

// Bytes that end where the readable memory ends, so a read past them is an access violation and not a lucky value.
class GuardedBytes {
public:
	explicit GuardedBytes(const Bytes& bytes) : _size(bytes.size())
	{
		constexpr std::size_t kPage = 4096;
		const std::size_t pages = (_size + kPage - 1) / kPage;
		_base = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, (pages + 1) * kPage, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
		if (!_base) throw std::bad_alloc();
		DWORD old = 0;
		VirtualProtect(_base + pages * kPage, kPage, PAGE_NOACCESS, &old);
		_data = _base + pages * kPage - _size;
		if (_size) std::memcpy(_data, bytes.data(), _size);
	}
	~GuardedBytes() { VirtualFree(_base, 0, MEM_RELEASE); }
	GuardedBytes(const GuardedBytes&) = delete;
	GuardedBytes& operator=(const GuardedBytes&) = delete;
	const std::uint8_t* data() const { return _data; }
	std::size_t size() const { return _size; }

private:
	std::uint8_t* _base = nullptr;
	std::uint8_t* _data = nullptr;
	std::size_t _size = 0;
};
}

void* operator new(std::size_t size) { return pfiles::Allocate(size); }
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }
