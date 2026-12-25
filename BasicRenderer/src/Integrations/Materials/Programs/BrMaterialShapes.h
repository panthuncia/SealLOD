#pragma once

#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

// Materials whose drawn shape changes without their objects moving: a cutout or a displacement that follows time, a per-frame
// dynamic value or an edit. The program table finds them (BrMaterialProgramTable::TakeShapeChanges), the material manager publishes
// them by material id, and the shadow maps' instance changes (BrCLodInstanceChanges) report their objects as moved casters.
namespace br::render {

	// By material row or, once translated, by material id.
	struct MaterialShapeChanges {
		std::vector<uint32_t> timed;                        // the shape follows time: every one there is now
		std::vector<std::pair<uint32_t, float>> displacing; // and its displacement's bound, object units: every one there is now
		std::vector<uint32_t> changed;                      // the shape changed with the storage post below
		std::vector<uint64_t> changedObjects;               // objects (stable scene ids) whose per-instance values changed theirs
		uint64_t rootRevision = 0;                          // the module publications' root holding that post
	};

	// Between the material acceptance domain, which publishes, and the render thread, which takes.
	class BrMaterialShapes {
	public:
		struct State {
			std::unordered_set<uint32_t> timed;
			std::unordered_map<uint32_t, float> displacing;
			// Changes since the last Take, with the newest root revision that holds each.
			std::unordered_map<uint32_t, uint64_t> changed;
			std::unordered_map<uint64_t, uint64_t> changedObjects;
		};

		void Publish(const MaterialShapeChanges& changes) {
			std::scoped_lock lock(m_mutex);
			m_state.timed = { changes.timed.begin(), changes.timed.end() };
			m_state.displacing = { changes.displacing.begin(), changes.displacing.end() };
			for (const uint32_t material : changes.changed) m_state.changed[material] = changes.rootRevision;
			for (const uint64_t object : changes.changedObjects) m_state.changedObjects[object] = changes.rootRevision;
			m_fresh = true;
		}

		// Moves what was published since the last call into `state`; false (and `state` as it was) when nothing was.
		bool Take(State& state) {
			std::scoped_lock lock(m_mutex);
			if (!m_fresh) return false;
			m_fresh = false;
			state = m_state;
			m_state.changed.clear();
			m_state.changedObjects.clear();
			return true;
		}

	private:
		std::mutex m_mutex;
		State m_state;
		bool m_fresh = false;
	};

} // namespace br::render
