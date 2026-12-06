// BasicRenderer's task runner for CLod (CLodRuntime.h), over its unified task scheduler, for BasicRenderer's CLod host services
// (MakeBrCLodHostServices).
#include "Integrations/CLod/BrCLodRuntime.h"

#include <utility>

#include "BasicRenderer/Streaming/TaskScheduler.h"

namespace clod {

	namespace {

		br::TaskLane ToBr(CLodTaskLane lane) {
			switch (lane) {
			case CLodTaskLane::FrameCritical: return br::TaskLane::FrameCritical;
			case CLodTaskLane::Background: return br::TaskLane::Background;
			case CLodTaskLane::Streaming: break;
			}
			return br::TaskLane::Streaming;
		}

		br::TaskDomain ToBr(CLodTaskKind kind) {
			switch (kind) {
			case CLodTaskKind::GeometryStreaming: return br::TaskDomain::GeometryStreaming;
			case CLodTaskKind::GpuBufferBuild: return br::TaskDomain::GpuBufferBuild;
			case CLodTaskKind::General: break;
			}
			return br::TaskDomain::General;
		}

		class BrTaskContext final : public CLodTaskContext {
		public:
			explicit BrTaskContext(const br::TaskContext* context) : m_context(context) {}
			bool StopRequested() const noexcept override { return m_context && m_context->StopRequested(); }

		private:
			const br::TaskContext* m_context;
		};

		class BrTaskScope final : public ICLodTaskScope {
		public:
			explicit BrTaskScope(br::TaskScope scope) : m_scope(std::move(scope)) {}
			void Cancel() noexcept override { m_scope.Cancel(); }
			void Wait() override { m_scope.Wait(); }
			void CancelAndWait() override { m_scope.CancelAndWait(); }
			const br::TaskScope& Scope() const noexcept { return m_scope; }

		private:
			br::TaskScope m_scope;
		};

		br::TaskScope ScopeOf(const std::shared_ptr<ICLodTaskScope>& scope) {
			const auto* own = dynamic_cast<const BrTaskScope*>(scope.get());
			return own ? own->Scope() : br::TaskScope{};
		}

		class BrTaskRunner final : public ICLodTaskRunner {
		public:
			std::shared_ptr<ICLodTaskScope> CreateScope(std::string_view name) override {
				auto& scheduler = br::TaskSchedulerManager::GetInstance();
				if (!scheduler.IsInitialized()) return {};
				auto scope = scheduler.CreateScope(name);
				if (!scope.Valid()) return {};
				return std::make_shared<BrTaskScope>(std::move(scope));
			}

			bool Submit(const std::shared_ptr<ICLodTaskScope>& scope, CLodTaskLane lane, CLodTaskKind kind, std::string_view name,
				CLodTask task) override {
				auto& scheduler = br::TaskSchedulerManager::GetInstance();
				if (!scope) {
					// The process's scope: the scheduler's scopeless submission, as CLod's process-wide work always used.
					return scheduler.Submit(ToBr(lane), ToBr(kind), name, [task = std::move(task)]() {
						const BrTaskContext context(nullptr);
						task(context);
					});
				}
				const auto brScope = ScopeOf(scope);
				if (!brScope.Valid()) return false;
				return scheduler.Submit(brScope, ToBr(lane), ToBr(kind), name, [task = std::move(task)](const br::TaskContext& context) {
					const BrTaskContext wrapped(&context);
					task(wrapped);
				});
			}

			bool SubmitBlockingIo(const std::shared_ptr<ICLodTaskScope>& scope, CLodTaskKind kind, std::string_view name,
				CLodTask blockingOperation, CLodTaskLane continuationLane, CLodTask continuation) override {
				const auto brScope = ScopeOf(scope);
				if (!brScope.Valid()) return false;
				return br::TaskSchedulerManager::GetInstance().SubmitBlockingIo(brScope, ToBr(kind), name,
					[operation = std::move(blockingOperation)](const br::TaskContext& context) {
						const BrTaskContext wrapped(&context);
						operation(wrapped);
					},
					ToBr(continuationLane),
					[continuation = std::move(continuation)](const br::TaskContext& context) {
						const BrTaskContext wrapped(&context);
						if (continuation) continuation(wrapped);
					});
			}

			void ParallelFor(std::string_view name, size_t itemCount, const std::function<void(size_t)>& func) override {
				br::TaskSchedulerManager::GetInstance().ParallelFor(name, itemCount, func);
			}

			uint32_t BlockingThreadCount() const noexcept override {
				return br::TaskSchedulerManager::GetInstance().BlockingThreadCount();
			}
		};

	} // namespace

} // namespace clod

namespace br::render {

	std::shared_ptr<clod::ICLodTaskRunner> MakeBrCLodTaskRunner() {
		return std::make_shared<clod::BrTaskRunner>();
	}

} // namespace br::render
