// The state graph forgets a static transaction, with everything its groups hold, once no group is published from it, and never
// while a scene page can still need it. CPU only.
//
// Groups come and go like cells do, in transactions that spread over all pages, with page builds in flight all the time. The
// bookkeeping is the coordinator's: owners per page, a pending delta, one build per page at a time.

#include <array>
#include <cstdio>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <utility>
#include <vector>

#include <BasicRenderer/Streaming/StaticSceneArtifacts.h>
#include <BasicRenderer/Streaming/TaskScheduler.h>

#include "Runtime/Publication/StaticStateArtifacts.h"
#include "Runtime/StateGraph/AsyncStateGraph.h"
#include "StaticImport/StaticTransactionUses.h"

using namespace br::render;
using br::staticimport::StaticTransactionUses;

namespace {

int g_failures = 0;

void Check(bool holds, const char* what) {
	if (holds || g_failures++ >= 20) return;
	std::printf("FAILED: %s\n", what);
	std::fflush(stdout);
}

struct Page {
	std::map<std::uint64_t, ArtifactVersionID> owners;
	std::map<std::uint64_t, ArtifactVersionID> pending;
	std::set<std::uint64_t> removals;
	std::vector<std::uint64_t> submitted;
	ArtifactVersionHandle building;
	ArtifactVersionID ready;
	std::shared_ptr<const PublishedStaticScenePage> payload;
	std::uint64_t revision = 0;
};

struct Transaction {
	std::weak_ptr<const int> held;
	std::size_t groups = 0;
};

class Scene {
public:
	explicit Scene(TaskSchedulerManager& scheduler) : m_graph(scheduler, "StaticTransactions") { RegisterStaticStateProducers(m_graph); }
	~Scene() { m_graph.Shutdown(); }

	void Admit(std::mt19937& random) {
		const auto id = ++m_transaction;
		auto input = std::make_shared<StaticTransactionBuildInput>();
		input->transactionID = id;
		input->streamGeneration = 1;
		input->sourceFingerprint = id;
		auto held = std::make_shared<const int>(0);
		std::set<std::uint64_t> groups;
		// Some of the groups are published already, and move to this transaction.
		for (const auto wanted = 1u + random() % 6u; groups.size() < wanted;) groups.insert(random() % 400u + 1u);
		for (const auto group : groups) input->groups.push_back({ group, 0, 1, 1, 1, held });
		input->groupCount = input->drawRecordCount = input->activeEntryCount = input->placementCount = groups.size();
		m_transactions[id].held = held;
		const auto request = m_graph.Request({ ArtifactKind::StaticTransaction, id, 0 }, 1, {},
			ArtifactPayload::Make<StaticTransactionBuildInput>(std::move(input)), id);
		Check(static_cast<bool>(request), "the graph takes a transaction");
		const auto version = request.version;
		m_uses.Add(version);
		for (const auto group : groups) {
			if (random() % 8u == 0u) continue; // refused, like a group that has gone meanwhile
			auto& page = m_pages[StaticScenePageIndex(group)];
			m_uses.Add(version);
			if (const auto old = page.owners.find(group); old != page.owners.end()) Drop(old->second);
			page.owners[group] = page.pending[group] = version;
			page.removals.erase(group);
			++m_transactions[id].groups;
		}
		m_uses.Remove(version, Building());
	}

	void Retire(std::mt19937& random) {
		auto& page = m_pages[random() % m_pages.size()];
		if (page.owners.empty()) return;
		Retire(page, std::next(page.owners.begin(), random() % page.owners.size())->first);
	}

	void RetireAll() {
		for (auto& page : m_pages)
			while (!page.owners.empty()) Retire(page, page.owners.begin()->first);
	}

	void Submit() {
		for (std::size_t index = 0; index < m_pages.size(); ++index) {
			auto& page = m_pages[index];
			if (page.building || (page.pending.empty() && page.removals.empty())) continue;
			auto input = std::make_shared<StaticScenePageBuildInput>();
			input->pageIndex = static_cast<std::uint32_t>(index);
			input->sourceFingerprint = ++m_fingerprint;
			input->basePage = page.ready;
			input->basePagePayload = page.payload;
			std::set<ArtifactVersionID> versions;
			page.submitted.clear();
			for (const auto& [group, version] : page.pending) {
				input->groupOwners.push_back({ group, version });
				versions.insert(version);
				page.submitted.push_back(group);
			}
			input->removedGroupIDs.assign(page.removals.begin(), page.removals.end());
			page.pending.clear();
			page.removals.clear();
			std::vector<ArtifactRequirement> requirements;
			for (const auto& version : versions) requirements.push_back(Exact(version, ArtifactReadiness::CpuReady));
			// Posted, as the coordinator does: such a page does not pin the versions it reads.
			const auto request = m_graph.PostRequest({ { ArtifactKind::StaticScenePage, index + 1u, 0 }, ++page.revision, std::move(requirements),
				ArtifactPayload::Make<StaticScenePageBuildInput>(std::move(input)), m_fingerprint });
			Check(static_cast<bool>(request), "the graph takes a page");
			page.building = request.Handle();
		}
	}

	// Retires groups whose page is being built with them, all groups of their transaction among them now and then.
	void RetireBuilding(std::mt19937& random) {
		for (auto& page : m_pages) {
			if (!page.building || random() % 2u) continue;
			for (const auto group : std::exchange(page.submitted, {}))
				if (page.owners.contains(group)) Retire(page, group);
		}
	}

	// The builds that ended.
	void Collect() {
		for (std::size_t index = 0; index < m_pages.size(); ++index) {
			auto& page = m_pages[index];
			if (!page.building) continue;
			const auto snapshot = m_graph.Snapshot(page.building.version);
			if (snapshot.readiness == ArtifactReadiness::Failed || snapshot.readiness == ArtifactReadiness::Cancelled) {
				Check(false, "a page build finds its transactions");
				page.building = {};
				continue;
			}
			if (!ArtifactReachedMilestone(snapshot.readiness, ArtifactReadiness::CpuReady)) continue;
			page.payload = snapshot.payload.Get<PublishedStaticScenePage>();
			page.ready = page.building.version;
			page.building = {};
			m_uses.PageBuildEnded(index);
		}
	}

	void Release() {
		const auto unused = m_uses.TakeUnused();
		m_released += unused.size();
		if (m_release) m_graph.ReleaseBatch(unused);
	}

	void Settle() {
		for (int pass = 0; pass < 4; ++pass) {
			Submit();
			m_graph.WaitIdle();
			Collect();
			Release();
		}
		m_graph.WaitIdle();
	}

	// Transactions that are still held, with how many could be: a page keeps the layers it was built from.
	[[nodiscard]] std::size_t Held() const {
		std::size_t held = 0;
		for (const auto& [id, transaction] : m_transactions) held += !transaction.held.expired();
		return held;
	}

	void CheckOwnersAreHeld() const {
		for (const auto& page : m_pages)
			for (const auto& [group, version] : page.owners)
				Check(!m_transactions.at(version.address.primaryID).held.expired(), "a published group keeps what it holds");
	}

	void ForgetPages() {
		for (auto& page : m_pages) page.payload.reset();
		for (std::size_t index = 0; index < m_pages.size(); ++index) m_graph.Release({ ArtifactKind::StaticScenePage, index + 1u, 0 });
		m_graph.WaitIdle();
	}

	[[nodiscard]] const StaticTransactionUses& Uses() const { return m_uses; }
	[[nodiscard]] std::size_t Released() const { return m_released; }
	[[nodiscard]] std::size_t Transactions() const { return m_transactions.size(); }

	bool m_release = true;

private:
	[[nodiscard]] StaticTransactionUses::Pages Building() const {
		StaticTransactionUses::Pages building;
		for (std::size_t index = 0; index < m_pages.size(); ++index) building[index] = static_cast<bool>(m_pages[index].building);
		return building;
	}

	void Drop(const ArtifactVersionID& version) { m_uses.Remove(version, Building()); }

	void Retire(Page& page, std::uint64_t group) {
		Drop(page.owners.at(group));
		page.owners.erase(group);
		page.pending.erase(group);
		page.removals.insert(group);
	}

	AsyncStateGraph m_graph;
	std::array<Page, kStaticScenePageCount> m_pages;
	std::map<std::uint64_t, Transaction> m_transactions;
	StaticTransactionUses m_uses;
	std::uint64_t m_transaction = 0;
	std::uint64_t m_fingerprint = 0;
	std::size_t m_released = 0;
};

} // namespace

int main(int argc, char**) {
	auto& scheduler = TaskSchedulerManager::GetInstance();
	scheduler.Initialize({});
	for (std::uint32_t seed = 1; seed <= 4u; ++seed) {
		std::mt19937 random(seed);
		Scene scene(scheduler);
		scene.m_release = argc < 2; // any argument: the graph is never told, and the test has to fail
		for (int step = 0; step < 1500; ++step) {
			scene.Admit(random);
			for (int count = 0; count < 6; ++count) scene.Retire(random);
			if (step % 3 == 0) {
				scene.Submit();
				scene.RetireBuilding(random);
				scene.Release();
			}
			scene.Collect();
			scene.Release();
		}
		scene.Settle();
		scene.CheckOwnersAreHeld();
		const auto held = scene.Held();
		scene.RetireAll();
		scene.Settle();
		Check(scene.Uses().InUse() == 0, "no use is left once every group is retired");
		Check(scene.Released() == scene.Transactions(), "every transaction is released once");
		scene.ForgetPages();
		const auto left = scene.Held();
		Check(left == 0, "nothing holds a transaction once its groups and the pages are gone");
		std::printf("seed %u: %zu transactions, %zu held while groups were published, %zu at the end\n", seed, scene.Transactions(), held, left);
	}
	scheduler.Cleanup();
	if (g_failures) std::printf("%d failures\n", g_failures);
	return g_failures ? 1 : 0;
}
