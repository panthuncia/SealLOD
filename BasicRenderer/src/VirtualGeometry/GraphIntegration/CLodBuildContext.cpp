#include "BasicRenderer/Extensions/VirtualGeometry/CLodBuildContext.h"

#include <utility>

#include "VirtualGeometry/GraphIntegration/CLodDiagnosticsRegistry.h"
#include "VirtualGeometry/Streaming/CLodStreamingGraphBinding.h"

namespace clod {

	void CLodBuildContext::Begin(Inputs inputs) {
		std::scoped_lock lock(m_mutex);
		m_inputs = std::move(inputs);
		m_inBuild = true;
	}

	void CLodBuildContext::End() {
		std::scoped_lock lock(m_mutex);
		m_inBuild = false;
	}

	bool CLodBuildContext::InBuild() const {
		std::scoped_lock lock(m_mutex);
		return m_inBuild;
	}

	CLodStreamingGraphBinding* CLodBuildContext::StreamingBinding() {
		std::scoped_lock lock(m_mutex);
		// Graphs are built only inside a build; without one there is no binding.
		if (!m_inBuild) {
			return nullptr;
		}
		// The binding is the core's epoch's: the opaque variant owns streaming. A variant of another epoch (alpha, in Shading) writes
		// its feedback into the same objects: this build's when it declares the core's epoch, else the attached graphs'.
		if (!m_inputs.declaresCore) {
			return m_inputs.attachedStreaming.get();
		}
		if (!m_streaming) {
			// The attached binding's buffers again, so Shading's graph (the alpha variant, the streaming tail) keeps working with a
			// rebuild's. Not with the shadow variant: its lists are per build, and the tail's readback copies them, so new buffers
			// then, and the host rebuilds Shading with them.
			const auto& previous = m_inputs.attachedStreaming;
			m_streaming = previous && !m_inputs.buildHasShadowVariant && !previous->HasVirtualShadowResources()
				? CLodStreamingGraphBinding::CreateSharing(*previous)
				: CLodStreamingGraphBinding::Create();
		}
		return m_streaming.get();
	}

	std::shared_ptr<CLodStreamingGraphBinding> CLodBuildContext::Streaming() const {
		std::scoped_lock lock(m_mutex);
		return m_streaming;
	}

	void CLodBuildContext::RecordDiagnostic(CLodDiagnosticRecord record) {
		std::unique_lock lock(m_mutex);
		if (!m_inBuild) {
			// Outside the build, as an ECS write outside one was: applied now.
			lock.unlock();
			CLodDiagnosticsRegistry::Instance().Apply(record);
			return;
		}
		// The scope of the thread making the record (the host's declaration epoch), read on that thread.
		const auto scope = m_inputs.diagnosticScope;
		lock.unlock();
		record.scope = scope ? scope() : 0u;
		lock.lock();
		m_diagnostics.push_back(std::move(record));
	}

	std::vector<CLodDiagnosticRecord> CLodBuildContext::TakeDiagnostics() {
		std::scoped_lock lock(m_mutex);
		return std::exchange(m_diagnostics, {});
	}

} // namespace clod
