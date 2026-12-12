#pragma once
// What the program runtime learns back from frames (Materials_Overhaul_Plan.md §11.1, OP6b.2c): the footprint feedback words, turned
// into textures' footprints for a host's sink, and the record cursor's demand, which grows the record pool. The host copies the
// buffers back (its readback service) when the module asks; the module keeps the cadence and reads the words.
//
// CPU-only and free of renderer types. Each class is driven from the host's commit thread; a readback's answer may arrive on any
// thread.

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

#include "Materials/ProgramRuntime.h"
#include "SlabCore/MaterialFeedback.h"

namespace materials {

	// One buffer read back at a cadence: one request in flight, asked every `everyCommits` commits, and asked again when one has
	// gone unanswered for `retryCommits` (the first request after a host's graph rebuild can wait seconds). A late answer is still
	// taken.
	class WordsReadback {
	  public:
		// The host's copy of the buffer after a frame: it calls `answer` with the words (any thread, at most once) and returns
		// whether it could ask.
		using Answer = std::function<void(std::vector<uint32_t> words)>;
		using Request = std::function<bool(Answer answer)>;
		struct Config {
			uint32_t everyCommits = 8u;
			uint32_t retryCommits = 16u;
		};
		WordsReadback() : WordsReadback(Config{}) {}
		explicit WordsReadback(Config config);

		// One commit: asks through `request` (empty: the host cannot read back now) when it is time.
		void Tick(const Request &request);
		struct Words {
			std::vector<uint32_t> words;
			uint64_t sequence = 0; // the request they answer (1, 2, ...)
		};
		// The newest answer not taken yet.
		std::optional<Words> Take();
		// The requests made so far (the next request's sequence is this plus one).
		uint64_t Requests() const { return m_sequence; }

	  private:
		struct Shared {
			std::mutex mutex;
			std::optional<Words> answer;
			std::atomic<bool> inFlight{false};
		};
		Config m_config;
		std::shared_ptr<Shared> m_shared;
		uint32_t m_commitsSinceRequest = 0;
		uint64_t m_sequence = 0;
	};

	// Footprint feedback (Materials_Cutover.md stage 3e; MaterialsShaders/include/materialFootprint.hlsli): per instance row,
	// kBases words, each the finest log2 footprint of one coordinate base its program reports. Every readback is turned into the
	// textures' footprints with the program's feedback plan (a role with no base takes the finest of its instance's bases). The
	// host resets the words once a readback has copied them (BasicRenderer in the readback's own submission, after the copy).
	class FootprintFeedback {
	  public:
		static constexpr uint32_t kBases = slab::mg::kFeedbackMaxBases;
		static constexpr uint32_t kInitialRows = 64u;

		// The buffer's words: kBases per instance row, grown with the runtime's rows (doubling), never shrunk.
		uint32_t Words() const { return m_words; }
		// One commit: whether the buffer must grow to Words() (and be reset) for the runtime's instance rows. Answers of the old
		// size are then dropped.
		bool Grow(const ProgramRuntime &runtime);

		// One commit's readback (`readback`'s cadence; `request` empty while the host has no sink or cannot read back).
		void Tick(const WordsReadback::Request &request) { m_readback.Tick(request); }
		// The host's streaming: the textures' footprints of one answer.
		using Sink = std::function<void(std::span<const TextureFootprint>)>;
		// The last answer, as textures' footprints for `sink` (none when it is empty, or no texture has one); then the rows
		// awaiting their first footprint are settled. Returns whether an answer arrived.
		bool Take(const ProgramRuntime &runtime, const Sink &sink);

		// An instance went live in the host: its streamed textures hold their bootstrap mip until a footprint reaches streaming,
		// so it awaits one (Materials_Cutover.md D12). Rows reading no streamed texture are not awaited.
		void NoteLive(uint32_t row, const ProgramRuntime &runtime);
		// Any thread. Live instances whose first footprint has not come: no answer to a request made after the instance went live
		// has shown it, and two such answers have not passed without it (an instance off screen).
		uint32_t AwaitingRows() const { return m_awaitingCount.load(std::memory_order_acquire); }

	  private:
		WordsReadback m_readback;
		uint32_t m_words = kInitialRows * kBases;
		struct Awaiting {
			uint64_t firstSequence = 0;
			uint32_t misses = 0;
		};
		std::unordered_map<uint32_t, Awaiting> m_awaiting;
		std::atomic<uint32_t> m_awaitingCount{0};
	};

	// The record pool (SurfaceContract.h): sized to the words the frames ask for (the record cursor's first word, read back),
	// grown by RecordPoolWordsFor, never shrunk.
	class RecordPoolGrowth {
	  public:
		// A frame asks for at most a high-preset record per pixel: under 2^30 words (4 GiB) even at 3840x2160 with the largest
		// records. A larger demand is not a frame's; it is refused rather than allocated.
		static constexpr uint64_t kMaxPlausibleDemand = uint64_t{1} << 30u;

		struct Step {
			uint32_t growTo = 0;      // the pool's new words, 0: keep it
			uint64_t demand = 0;      // the demand last read back
			bool implausible = false; // the demand was refused (reported once)
		};
		// One commit, before the readback's Tick: the pool's next size for the last demand read back.
		Step Commit(uint32_t capacity);
		void Tick(const WordsReadback::Request &request) { m_readback.Tick(request); }

	  private:
		WordsReadback m_readback;
		uint64_t m_demand = 0;
		bool m_reportedImplausible = false;
	};

} // namespace materials
