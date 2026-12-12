#include "Materials/ProgramFeedback.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "Materials/SurfaceContract.h"

namespace materials {

	WordsReadback::WordsReadback(Config config) : m_config(config), m_shared(std::make_shared<Shared>()) {}

	void WordsReadback::Tick(const Request &request) {
		++m_commitsSinceRequest;
		if (m_commitsSinceRequest >= m_config.retryCommits) m_shared->inFlight.store(false, std::memory_order_release);
		if (m_commitsSinceRequest < m_config.everyCommits || !request) return;
		if (m_shared->inFlight.exchange(true)) return;
		const uint64_t sequence = m_sequence + 1u;
		const bool asked = request([shared = m_shared, sequence](std::vector<uint32_t> words) {
			{
				std::scoped_lock lock(shared->mutex);
				shared->answer = Words{std::move(words), sequence};
			}
			shared->inFlight.store(false, std::memory_order_release);
		});
		if (!asked) {
			m_shared->inFlight.store(false, std::memory_order_release);
			return;
		}
		m_sequence = sequence;
		m_commitsSinceRequest = 0;
	}

	std::optional<WordsReadback::Words> WordsReadback::Take() {
		std::scoped_lock lock(m_shared->mutex);
		std::optional<Words> answer = std::move(m_shared->answer);
		m_shared->answer.reset();
		return answer;
	}

	bool FootprintFeedback::Grow(const ProgramRuntime &runtime) {
		const uint32_t words = static_cast<uint32_t>(runtime.Instances().Rows().size()) * kBases;
		if (words <= m_words) return false;
		m_words = std::max(words, m_words * 2u);
		return true;
	}

	void FootprintFeedback::NoteLive(uint32_t row, const ProgramRuntime &runtime) {
		if (!runtime.ReadsStreamedTextures(row)) return;
		m_awaiting[row] = {m_readback.Requests() + 1u, 0u};
		m_awaitingCount.store(static_cast<uint32_t>(m_awaiting.size()), std::memory_order_release);
	}

	bool FootprintFeedback::Take(const ProgramRuntime &runtime, const Sink &sink) {
		std::optional<WordsReadback::Words> answer = m_readback.Take();
		if (!answer) return false;
		const std::vector<uint32_t> &words = answer->words;
		std::vector<TextureFootprint> reports;
		// Instances awaiting their first footprint: settled once the reports are out. One is done when an answer to a request made
		// after it went live shows it, after two such answers without it, or when it is unused.
		std::vector<uint32_t> reportedRows;
		const auto settleAwaiting = [&] {
			for (auto it = m_awaiting.begin(); it != m_awaiting.end();) {
				const uint32_t row = it->first;
				const bool unused = runtime.Uses(row) == 0u;
				const bool counts = answer->sequence >= it->second.firstSequence;
				const bool seen = counts && std::ranges::find(reportedRows, row) != reportedRows.end();
				if (counts && !seen) ++it->second.misses;
				if (unused || seen || it->second.misses >= 2u) {
					it = m_awaiting.erase(it);
				} else {
					++it;
				}
			}
			m_awaitingCount.store(static_cast<uint32_t>(m_awaiting.size()), std::memory_order_release);
		};
		if (!sink) {
			settleAwaiting();
			return true;
		}
		const auto &rows = runtime.Instances().Rows();
		const auto &spans = runtime.Instances().Spans();
		const uint32_t instanceRows = static_cast<uint32_t>(std::min<size_t>(rows.size(), words.size() / kBases));
		for (uint32_t r = 0; r < instanceRows; ++r) {
			if (runtime.Uses(r) == 0u) continue;
			const uint32_t *base = words.data() + size_t{r} * kBases;
			float finest = std::numeric_limits<float>::infinity();
			for (uint32_t b = 0; b < kBases; ++b) {
				if (base[b] != slab::mg::kFootprintNone && base[b] != 0u) finest = std::min(finest, slab::mg::DecodeFootprint(base[b]));
			}
			if (!std::isfinite(finest)) continue;
			reportedRows.push_back(r);
			const uint32_t programIndex = rows[r].program;
			if (programIndex >= runtime.ProgramCount()) continue;
			const slab::mg::FeedbackPlan &plan = runtime.Program(programIndex).feedback;
			const std::vector<float> *offsets = runtime.FeedbackOffsets(r);
			for (uint32_t role = 0; role < plan.roles.size(); ++role) {
				const size_t span = size_t{rows[r].spanOffset} + role;
				if (span >= spans.size() || spans[span].streamingTextureID == 0u) continue;
				const slab::mg::RoleFeedback &f = plan.roles[role];
				float footprint = finest;
				if (f.base < kBases && base[f.base] != slab::mg::kFootprintNone && base[f.base] != 0u) {
					footprint = slab::mg::DecodeFootprint(base[f.base]);
					if (offsets && role < offsets->size()) footprint += (*offsets)[role];
				}
				reports.emplace_back(spans[span].streamingTextureID, footprint);
			}
		}
		if (!reports.empty()) sink(reports);
		settleAwaiting();
		return true;
	}

	RecordPoolGrowth::Step RecordPoolGrowth::Commit(uint32_t capacity) {
		if (auto answer = m_readback.Take(); answer && !answer->words.empty()) m_demand = answer->words[0]; // the frame's records' words
		Step step;
		step.demand = m_demand;
		if (m_demand > kMaxPlausibleDemand) {
			step.implausible = !m_reportedImplausible;
			m_reportedImplausible = true;
		} else if (m_demand > capacity) {
			step.growTo = surface::RecordPoolWordsFor(m_demand);
		}
		return step;
	}

} // namespace materials
