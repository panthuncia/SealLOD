// SlabProgramRegistry (docs/material/Slab_Implementation_Plan.md P3.2, P3.4): slots bind to programs interned by topology
// hash; a program no slot names retires only once the publication that stopped naming it is acknowledged, and only then is
// its id reused. CPU-only: the registry has no renderer dependencies.

#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <Materials/SlabProgramRegistry.h>

using materials::SlabProgramDesc;
using materials::SlabProgramRegistry;

namespace {

	void Require(bool condition, const std::string& message) {
		if (!condition) {
			throw std::runtime_error(message);
		}
	}

	SlabProgramDesc Program(uint64_t hash, uint32_t programTemplate = 1u) {
		SlabProgramDesc desc;
		desc.topologyHash = hash;
		desc.programTemplate = programTemplate;
		desc.tier = programTemplate == 4u ? 1u : 0u;
		desc.closureCount = programTemplate == 4u ? 2u : 1u;
		return desc;
	}

	// Two slots with one topology share an id; ids start at 1; the desc round-trips.
	void TestInterning() {
		SlabProgramRegistry registry;
		const uint32_t a = registry.BindSlot(0, Program(0xA, 4u), 1);
		const uint32_t b = registry.BindSlot(7, Program(0xA, 4u), 1);
		const uint32_t c = registry.BindSlot(3, Program(0xC), 1);
		Require(a == 1u && b == a && c == 2u, "interning by topology hash");
		Require(registry.SlotProgram(7) == a && registry.SlotProgram(3) == c && registry.SlotProgram(5) == 0u && registry.SlotProgram(100) == 0u, "slot lookup");
		SlabProgramDesc desc;
		Require(registry.TryGetProgram(a, desc) && desc.topologyHash == 0xA && desc.tier == 1u && desc.closureCount == 2u, "program desc");
		Require(!registry.TryGetProgram(0, desc) && !registry.TryGetProgram(9, desc), "no program 0 or past the end");
		const auto stats = registry.Stats();
		Require(stats.live == 2u && stats.retiring == 0u && stats.highWater == 2u && stats.acquisitions == 3u, "stats");
	}

	// Rebinding a slot to its own program keeps it live (acquire before release); template 0 unbinds.
	void TestRebindAndLegacy() {
		SlabProgramRegistry registry;
		const uint32_t id = registry.BindSlot(0, Program(0xA), 1);
		Require(registry.BindSlot(0, Program(0xA), 2) == id, "rebind to the same program");
		registry.Acknowledge(2);
		Require(registry.Stats().live == 1u, "a rebind never retires the program");
		Require(registry.BindSlot(0, Program(0xA, 0u), 3) == 0u && registry.SlotProgram(0) == 0u, "a legacy row unbinds the slot");
		Require(registry.Stats().retiring == 1u, "the program now waits for acknowledgement");
		registry.UnbindSlot(0, 4); // already unbound: no double release
		registry.UnbindSlot(50, 4);
		Require(registry.Stats().retiring == 1u, "unbinding an unbound slot changes nothing");
	}

	// A released program survives until its release revision is acknowledged; its id is reused only after that.
	void TestRetirementAndReuse() {
		SlabProgramRegistry registry;
		const uint32_t a = registry.BindSlot(0, Program(0xA), 1);
		const uint32_t b = registry.BindSlot(1, Program(0xB), 1);
		registry.UnbindSlot(0, 5);
		registry.Acknowledge(4);
		SlabProgramDesc desc;
		Require(registry.TryGetProgram(a, desc) && registry.Stats().retiring == 1u, "not retired before its revision is acknowledged");
		Require(registry.BindSlot(2, Program(0xD), 5) == 3u, "a retiring id is not reused");
		registry.Acknowledge(5);
		Require(!registry.TryGetProgram(a, desc) && registry.Stats().freeIds == 1u, "retired at acknowledgement");
		Require(registry.BindSlot(3, Program(0xE), 6) == a, "a retired id is reused");
		Require(registry.TryGetProgram(a, desc) && desc.topologyHash == 0xE, "the reused id names the new program");
		Require(registry.SlotProgram(1) == b, "other slots are untouched");
	}

	// A program released and named again before acknowledgement keeps its id (a frame may still read it).
	void TestRevival() {
		SlabProgramRegistry registry;
		const uint32_t a = registry.BindSlot(0, Program(0xA), 1);
		registry.BindSlot(0, Program(0xB), 2); // slot moves away: 0xA retiring
		Require(registry.BindSlot(1, Program(0xA), 3) == a, "revived before retirement keeps its id");
		registry.Acknowledge(10);
		SlabProgramDesc desc;
		Require(registry.TryGetProgram(a, desc) && registry.Stats().live == 2u && registry.Stats().retiring == 0u, "a revived program does not retire");
	}

	// Concurrent binds from several threads (rows are journaled on the acceptance domain and under reservation locks).
	void TestConcurrentBinds() {
		SlabProgramRegistry registry;
		constexpr uint32_t kThreads = 8;
		constexpr uint32_t kSlotsPerThread = 2000;
		std::vector<std::thread> threads;
		for (uint32_t t = 0; t < kThreads; ++t) {
			threads.emplace_back([&registry, t] {
				for (uint32_t i = 0; i < kSlotsPerThread; ++i) {
					const uint32_t slot = t * kSlotsPerThread + i;
					registry.BindSlot(slot, Program(1 + (slot % 16)), 1);
					if (i % 3 == 0) {
						registry.UnbindSlot(slot, 2);
					}
				}
			});
		}
		for (std::thread& thread : threads) {
			thread.join();
		}
		const auto stats = registry.Stats();
		Require(stats.live == 16u && stats.highWater == 16u && stats.acquisitions == kThreads * kSlotsPerThread, "16 shared programs");
		registry.Acknowledge(2);
		Require(registry.Stats().live == 16u && registry.Stats().freeIds == 0u, "programs still named survive");
	}

	struct TestCase {
		const char* name;
		void (*fn)();
	};

} // namespace

int main() {
	const TestCase tests[] = {
		{ "Interning", TestInterning },
		{ "RebindAndLegacy", TestRebindAndLegacy },
		{ "RetirementAndReuse", TestRetirementAndReuse },
		{ "Revival", TestRevival },
		{ "ConcurrentBinds", TestConcurrentBinds },
	};
	int failures = 0;
	for (const TestCase& test : tests) {
		try {
			test.fn();
			std::printf("PASS %s\n", test.name);
		} catch (const std::exception& e) {
			std::printf("FAIL %s: %s\n", test.name, e.what());
			++failures;
		}
	}
	return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
