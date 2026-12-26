#pragma once

// Admission of callbacks that run outside the static import runtime's own task scope.
//
// The renderer state graph outlives the runtime. It runs the runtime's artifact
// producers and exact-version continuations in its own scope, and it can release a
// capacity reservation whose wake reaches the runtime. Each such callback holds the
// gate by shared_ptr and enters it before it touches the runtime, or anything a host
// may free after StaticImportRuntime::Shutdown.
//
// Entering never blocks: a closed gate refuses. A callback already inside may run
// graph work inline (a synchronous graph request drains the graph on its caller's
// thread) or wait for another build, and either must end while CloseAndWait waits.

#include <atomic>
#include <cstdint>
#include <memory>
#include <utility>

namespace br::staticimport
{
	class StaticImportGraphGate
	{
	public:
		// Leaves the gate on destruction; false when the gate refused.
		class Pass
		{
		public:
			explicit Pass(StaticImportGraphGate* gate) noexcept : _gate(gate) {}
			~Pass() { if (_gate) _gate->Leave(); }
			Pass(const Pass&) = delete;
			Pass& operator=(const Pass&) = delete;
			[[nodiscard]] explicit operator bool() const noexcept { return _gate != nullptr; }

		private:
			StaticImportGraphGate* _gate;
		};

		// The caller holds the gate by shared_ptr for as long as the pass lives.
		[[nodiscard]] Pass Enter() noexcept
		{
			auto state = _state.load(std::memory_order_acquire);
			while ((state & kClosed) == 0) {
				if (_state.compare_exchange_weak(state, state + 1, std::memory_order_acq_rel, std::memory_order_acquire)) return Pass{ this };
			}
			return Pass{ nullptr };
		}

		// Refuses every later entry and returns once nobody is inside. Not from inside
		// the gate: it would wait for its own caller.
		void CloseAndWait() noexcept
		{
			auto state = _state.fetch_or(kClosed, std::memory_order_acq_rel) | kClosed;
			while (state != kClosed) {
				_state.wait(state, std::memory_order_acquire);
				state = _state.load(std::memory_order_acquire);
			}
		}

		// `callback`, which returns nothing, run inside the gate or not at all.
		template <class Callback>
		[[nodiscard]] static auto Guard(std::shared_ptr<StaticImportGraphGate> gate, Callback callback)
		{
			return [gate = std::move(gate), callback = std::move(callback)](const auto&... arguments) {
				if (const auto pass = gate->Enter()) callback(arguments...);
			};
		}

	private:
		static constexpr std::uint32_t kClosed = 1u << 31u;

		void Leave() noexcept
		{
			if (_state.fetch_sub(1, std::memory_order_acq_rel) == (kClosed | 1u)) _state.notify_all();
		}

		// How many are inside, and kClosed.
		std::atomic<std::uint32_t> _state{ 0 };
	};
}
