#include "Lighting/PathTracing/PathTracePrograms.h"

#include <ORGModuleServices/Modules/ShaderInterfaceDeclare.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <exception>
#include <format>
#include <map>
#include <thread>
#include <unordered_set>

#include <spdlog/spdlog.h>

#include <BasicRenderer/Streaming/TaskScheduler.h>

#include "Integrations/Materials/Programs/BrMaterialPrograms.h"
#include "Integrations/Materials/Programs/BrProgramHostInterface.h"
#include "Pipeline/ShaderCompilation/CompileCostReport.h"
#include "Render/PassBuilders.h"
#include "Render/ShaderAPI.h"
#include "Runtime/Settings/RendererSettingsHelpers.h"

namespace br::render {

	namespace {
		constexpr const wchar_t* kPathTraceLibrary = L"Shaders/PathTracing/pathTrace.lib.hlsl";
		constexpr const wchar_t* kPathTraceTarget = L"lib_6_10";

		// Closest hits Select asked for whose compiles have not ended (PathTraceProgramsCompiling).
		std::atomic<uint32_t> g_programsCompiling{ 0 };

		std::string Narrow(const std::wstring& text) {
			std::string out;
			out.reserve(text.size());
			for (const wchar_t c : text) out.push_back(static_cast<char>(c));
			return out;
		}

		uint64_t Mix(uint64_t hash, const std::wstring& text) {
			for (const wchar_t c : text) hash = (hash ^ static_cast<uint64_t>(c)) * 1099511628211ull;
			return (hash ^ 0xFFFFull) * 1099511628211ull;
		}

		// The main library a program's closest hit takes its descriptor slots from: its path, target and defines.
		uint64_t MainLibraryKey(const RayTracingPipelineRecipe& base) {
			uint64_t hash = Mix(14695981039346656037ull, base.libraryPath);
			hash = Mix(hash, base.target);
			for (const auto& [name, value] : base.defines) hash = Mix(Mix(hash, name), value);
			return hash;
		}

		uint64_t LibraryKey(uint64_t mainKey, const RayTracingPipelineRecipe::Library& library) {
			uint64_t hash = Mix(mainKey, library.path);
			for (const auto& [name, value] : library.defines) hash = Mix(Mix(hash, name), value);
			return hash;
		}

		std::vector<DxcDefine> DxcDefines(const std::vector<std::pair<std::wstring, std::wstring>>& defines) {
			std::vector<DxcDefine> out;
			out.reserve(defines.size());
			for (const auto& [name, value] : defines) out.push_back({ name.c_str(), value.c_str() });
			return out;
		}

		// A program's closest hit compiled against the main library's slots. Throws when either does not compile.
		void CompileProgramLibrary(const std::wstring& mainPath, const std::wstring& target, const std::vector<std::pair<std::wstring, std::wstring>>& mainDefines,
			const ShaderLibrarySlots* mainSlots, const RayTracingPipelineRecipe::Library& library) {
			auto& manager = PSOManager::GetInstance();
			std::shared_ptr<const ShaderLibrarySlots> slots;
			if (mainSlots) {
				slots = std::make_shared<const ShaderLibrarySlots>(*mainSlots);
			} else {
				const auto defines = DxcDefines(mainDefines);
				slots = manager.CompileShaderLibrary(ShaderLibraryInfo(mainPath, target), defines).slotNames;
			}
			ShaderLibraryInfo info(library.path, target);
			info.fixedSlots = std::move(slots);
			for (const auto& shader : library.shaders) info.roots.push_back(shader.exportName);
			const auto defines = DxcDefines(library.defines);
			manager.CompileShaderLibrary(info, defines);
		}
	} // namespace

	PathTraceProgramLibrary MakePathTraceProgramLibrary(const std::vector<org::modules::PipelineShaderDefine>& binDefines, bool proxy, bool transmits,
		bool sceneTransmits) {
		PathTraceProgramLibrary out;
		std::wstring ns;
		for (const auto& define : binDefines) {
			if (define.name == L"MATERIAL_PROGRAM") ns = define.value;
			// The evaluation entry; the closest hit is this library's.
			if (define.name == L"MATERIALS_EVALUATE_PROGRAM") continue;
			// The proxy's bins read the row's proxy instance (materials_program_pixel.hlsli); its closest hit has its own switch.
			if (define.name == L"MATERIALS_PROGRAM_PROXY") continue;
			out.library.defines.emplace_back(define.name, define.value);
		}
		if (ns.empty()) return {};
		const std::wstring exportName = L"PathTraceHit_" + ns;
		out.library.path = kPathTraceLibrary;
		out.library.defines.emplace_back(L"PATH_TRACE_PROGRAM", L"1");
		out.library.defines.emplace_back(L"PATH_TRACE_PROGRAM_EXPORT", exportName);
		if (proxy) out.library.defines.emplace_back(L"PATH_TRACE_PROGRAM_PROXY", L"1");
		out.library.defines.emplace_back(L"PATH_TRACE_PROGRAM_TRANSMITS", sceneTransmits && (transmits || proxy) ? L"1" : L"0");
		// A check that the hit groups run: their primary hits glow (pathTrace.lib.hlsl).
		static const bool tint = br::runtime::renderer_settings::ReadTruthyEnvironmentFlag("BR_PT_PROGRAM_TINT");
		if (tint) out.library.defines.emplace_back(L"PATH_TRACE_PROGRAM_TINT", L"1");
		// The pixel watch's records of a program hit (PathTraceWatchProgramHit), compiled only with the watch on.
		if (PathTraceWatchRequested()) out.library.defines.emplace_back(L"PATH_TRACE_WATCH", L"1");
		out.library.shaders.push_back({ rhi::ShaderStage::ClosestHit, Narrow(exportName) });
		out.hitGroup = "PathTraceProgram_" + Narrow(ns);
		return out;
	}

	bool PathTraceWatchRequested() {
		static const bool requested = [] {
			const auto watch = br::runtime::renderer_settings::ReadEnvironmentString("ORGCLOD_RT_PIXEL_WATCH");
			return watch && std::strtof(watch->c_str(), nullptr) > 0.0f;
		}();
		return requested;
	}

	uint32_t PathTraceProgramsCompiling() { return g_programsCompiling.load(std::memory_order_acquire); }

	bool PathTraceSceneTransmits() {
		const auto set = BrMaterialPathTraceProgramSet();
		return set && set->transmits;
	}

	bool PathTraceSceneTransmitsIn(const std::vector<std::pair<std::wstring, std::wstring>>& defines) {
		for (const auto& [name, value] : defines) {
			if (name == kPathTraceSceneTransmitsDefine) return value != L"0";
		}
		return true;
	}

	PathTracePrecompile PrecompilePathTraceProgramLibraries(const std::vector<PathTraceProgramUnion>& unions,
		const std::vector<std::vector<std::pair<std::wstring, std::wstring>>>& mainDefineSets) {
		PathTracePrecompile result;
		// Each union's main libraries: the default library, then one per lens set, each with the union's leading defines first.
		struct Main {
			size_t unionIndex = 0;
			size_t lensSet = 0;
			std::vector<std::pair<std::wstring, std::wstring>> defines;
			ShaderLibraryBundle library;
			bool failed = false;
		};
		std::vector<Main> mains;
		for (size_t u = 0; u < unions.size(); ++u) {
			if (unions[u].binDefines.empty()) continue;
			for (size_t m = 0; m <= mainDefineSets.size(); ++m) {
				Main& main = mains.emplace_back();
				main.unionIndex = u;
				main.lensSet = m;
				main.defines = unions[u].leading;
				if (m > 0) main.defines.insert(main.defines.end(), mainDefineSets[m - 1].begin(), mainDefineSets[m - 1].end());
			}
		}
		if (mains.empty()) return result;
		TaskSchedulerManager::GetInstance().ParallelFor("br::render::PrecompilePathTraceProgramLibraries main", mains.size(), [&](std::size_t i) {
			Main& main = mains[i];
			try {
				const auto defines = DxcDefines(main.defines);
				main.library = PSOManager::GetInstance().CompileShaderLibrary(ShaderLibraryInfo(kPathTraceLibrary, kPathTraceTarget), defines);
			} catch (const std::exception& error) {
				spdlog::error("Path tracer program closest hits: the path tracer's library ({} defines) did not compile: {}", main.defines.size(), error.what());
				main.failed = true;
			}
		});
		for (const Main& main : mains) {
			if (main.failed) {
				result.failed.push_back(std::format("the path tracer's library ({} defines)", main.defines.size()));
				continue;
			}
			// The root-constant budget the provider interfaces share with the library's own names (BrProviderResources.h).
			if (const auto& slots = main.library.slotNames) {
				spdlog::info("Path tracer program closest hits: union {} of {}, library {} of {} uses {} of {} descriptor slots", main.unionIndex + 1,
					unions.size(), main.lensSet + 1, mainDefineSets.size() + 1, slots->mandatory.size() + slots->optional.size(),
					org::shaderapi::kNumResourceDescriptorIndicesRootConstants);
			}
		}
		// A closest hit's store key holds its main library's slot lists, not the main's defines: mains whose lists are equal (a lens
		// that adds no slot, or two unions that name the same slots) give the same closest hits. Each program compiles once per
		// distinct list and counts for every main with it whose union holds the program; workers on a second copy would only wait
		// for the first's compile in flight, holding their share of the loop.
		std::vector<std::vector<size_t>> sharing; // per distinct slot list: the mains with it, the first compiling
		for (size_t m = 0; m < mains.size(); ++m) {
			const auto& slots = mains[m].library.slotNames;
			if (mains[m].failed || !slots) continue;
			const auto same = std::ranges::find_if(sharing, [&](const std::vector<size_t>& group) {
				const auto& other = *mains[group.front()].library.slotNames;
				return other.mandatory == slots->mandatory && other.optional == slots->optional;
			});
			if (same != sharing.end()) same->push_back(m);
			else sharing.push_back({ m });
		}
		// The work: each distinct closest hit per slot list, in union order (the order the unions compiled in before D138).
		struct Work {
			size_t group = 0;
			PathTraceProgramLibrary library;
			std::vector<size_t> mains; // the mains it counts for
			uint64_t cost = 0;         // estimated: the program's text, twice with transmission (its lobe and interior events)
			bool transmits = false;
		};
		std::vector<Work> work;
		for (size_t g = 0; g < sharing.size(); ++g) {
			std::map<std::vector<std::pair<std::wstring, std::wstring>>, size_t> byDefines;
			for (const size_t m : sharing[g]) {
				const PathTraceProgramUnion& programUnion = unions[mains[m].unionIndex];
				const bool sceneTransmits = PathTraceSceneTransmitsIn(programUnion.leading);
				for (size_t index = 0; index < programUnion.binDefines.size(); ++index) {
					const bool proxy = index < programUnion.proxy.size() && programUnion.proxy[index];
					const bool transmits = index < programUnion.transmits.size() && programUnion.transmits[index];
					// A program that transmits makes its scene transmit: none is in a scene that does not.
					if (transmits && !proxy && !sceneTransmits) continue;
					PathTraceProgramLibrary library = MakePathTraceProgramLibrary(programUnion.binDefines[index], proxy, transmits, sceneTransmits);
					if (library.library.path.empty()) continue;
					const uint64_t cost = (index < programUnion.cost.size() ? programUnion.cost[index] : 1u) * (transmits && sceneTransmits ? 2u : 1u);
					const auto [found, added] = byDefines.try_emplace(library.library.defines, work.size());
					if (added) work.push_back({ g, std::move(library), {}, cost, transmits && sceneTransmits });
					work[found->second].mains.push_back(m);
				}
			}
		}
		// Longest first (CT2): the lanes below take them in order, so the long ones start at once and the loop ends on short ones.
		std::ranges::stable_sort(work, [](const Work& a, const Work& b) { return a.cost > b.cost; });
		std::atomic<size_t> compiled{ 0 };
		std::mutex failedMutex;
		// Each lane takes the next closest hit until none is left: their compiles take from seconds to minutes, so a lane that
		// drew a long one holds no other back, and no union waits for another's slowest (D138).
		br::CompileCostReport report;
		std::atomic<size_t> next{ 0 };
		const size_t lanes = (std::min)(work.size(), size_t{ 4 } * (std::max)(1u, std::thread::hardware_concurrency()));
		TaskSchedulerManager::GetInstance().ParallelFor("br::render::PrecompilePathTraceProgramLibraries", lanes, [&](std::size_t) {
			for (size_t item = next.fetch_add(1, std::memory_order_relaxed); item < work.size(); item = next.fetch_add(1, std::memory_order_relaxed)) {
				const Work& hit = work[item];
				const ShaderLibraryBundle& main = mains[sharing[hit.group].front()].library;
				try {
					report.Time(hit.transmits ? "closest hit, transmitting" : "closest hit", hit.cost, [&] {
						CompileProgramLibrary(kPathTraceLibrary, kPathTraceTarget, {}, main.slotNames.get(), hit.library.library);
					});
					compiled.fetch_add(hit.mains.size(), std::memory_order_relaxed);
				} catch (const std::exception& error) {
					spdlog::error("Path tracer program closest hits: {} did not compile: {}", hit.library.hitGroup, error.what());
					std::scoped_lock lock(failedMutex);
					for (const size_t m : hit.mains) {
						const size_t lensSet = mains[m].lensSet;
						result.failed.push_back(hit.library.hitGroup + (lensSet == 0 ? std::string() : std::format(" (lens set {})", lensSet)));
					}
				}
			}
		});
		report.Log("path tracer closest hits");
		result.compiled = compiled.load();
		return result;
	}

	struct PathTracePrograms::Shared {
		enum class State { Compiling, Ready, Failed };
		std::mutex mutex;
		std::unordered_map<uint64_t, State> libraries; // by LibraryKey
		// The programs of the last selection made with no closest hit compiling, by main library key. While any compiles, a
		// selection keeps to these (and the proxy), so the state object is built once per settled set, not once per closest hit.
		std::unordered_map<uint64_t, std::unordered_set<uint32_t>> settled;
		std::atomic<uint64_t> finished{ 0 };           // compiles that ended, either way
	};

	// One per process: a rebuilt graph's path tracer finds the closest hits already compiled.
	PathTracePrograms::PathTracePrograms() : m_shared([] {
		static const std::shared_ptr<Shared> shared = std::make_shared<Shared>();
		return shared;
	}()) {
		m_groupCapacity = 1024u;
		m_groups = DynamicStructuredBuffer<uint32_t>::CreateShared(m_groupCapacity, "PathTrace::ProgramGroups", false);
		m_groups->ReplaceData(std::vector<uint32_t>(m_groupCapacity, 0u));
	}

	uint64_t PathTracePrograms::Revision() const {
		const auto set = BrMaterialPathTraceProgramSet();
		return (set->revision << 32u) ^ m_shared->finished.load(std::memory_order_acquire);
	}

	PathTracePrograms::Selection PathTracePrograms::Select(const RayTracingPipelineRecipe& base, uint32_t firstGroup) {
		Selection selection;
		selection.recipe = base;
		const auto set = BrMaterialPathTraceProgramSet();
		const uint64_t mainKey = MainLibraryKey(base);
		selection.library = mainKey;
		// The hits' payload layout and lobes follow the main library's scene (D136), even while a new set waits for its graph.
		const bool sceneTransmits = PathTraceSceneTransmitsIn(base.defines);
		struct Ready {
			uint32_t index = 0;
			bool proxy = false;
			PathTraceProgramLibrary library;
		};
		std::vector<Ready> ready;
		bool compiling = false;
		{
			std::scoped_lock lock(m_shared->mutex);
			for (const auto& program : set->programs) {
				// A program that transmits in a set the main library was not made for (its graph is being rebuilt for the new scene:
				// RendererFrameUpdate.cpp): no hit group until then, as the preprocess compiles none for it (its rows take the proxy's).
				if (program.transmits && !program.proxy && !sceneTransmits) continue;
				PathTraceProgramLibrary library = MakePathTraceProgramLibrary(program.defines, program.proxy, program.transmits, sceneTransmits);
				if (library.library.path.empty()) continue;
				const uint64_t key = LibraryKey(mainKey, library.library);
				const auto found = m_shared->libraries.find(key);
				if (found == m_shared->libraries.end()) {
					m_shared->libraries.emplace(key, Shared::State::Compiling);
					g_programsCompiling.fetch_add(1, std::memory_order_acq_rel);
					TaskSchedulerManager::GetInstance().Submit(TaskLane::Streaming, TaskDomain::ShaderCompile, "PathTracePrograms::Compile",
						[shared = m_shared, key, mainPath = base.libraryPath, target = base.target, mainDefines = base.defines, library]() {
							Shared::State state = Shared::State::Failed;
							try {
								CompileProgramLibrary(mainPath, target, mainDefines, nullptr, library.library);
								state = Shared::State::Ready;
							} catch (const std::exception& error) {
								// Its rows shade through the proxy's hit group (or the fixed closest hit without a proxy instance).
								spdlog::error("Path tracer: {} has no hit group: {}", library.hitGroup, error.what());
							}
							{
								std::scoped_lock lock(shared->mutex);
								shared->libraries[key] = state;
							}
							shared->finished.fetch_add(1, std::memory_order_acq_rel);
							g_programsCompiling.fetch_sub(1, std::memory_order_acq_rel);
						});
					compiling = true;
					selection.awaitingProxy = selection.awaitingProxy || program.proxy;
					continue;
				}
				if (found->second == Shared::State::Compiling) {
					compiling = true;
					selection.awaitingProxy = selection.awaitingProxy || program.proxy;
				}
				if (found->second == Shared::State::Ready) ready.push_back({ program.index, program.proxy, std::move(library) });
			}
			// Each set of hit groups is its own state object, about 1 s in the driver with a dozen programs. Taking every closest
			// hit as it finished built one per hit group in a chain (13-16 s on SaveLab, Materials_Cutover.md stage 14b). While
			// any compiles, the selection is the last settled one, or the proxy alone before there is one: rows bound to a
			// program not in the table shade through their proxy row (PathTraceProgramGroup).
			auto& settled = m_shared->settled[mainKey];
			if (compiling) {
				std::erase_if(ready, [&](const Ready& program) { return !program.proxy && !settled.contains(program.index); });
			} else {
				settled.clear();
				for (const Ready& program : ready) settled.insert(program.index);
			}
		}
		std::ranges::sort(ready, {}, &Ready::index);
		uint32_t words = 1u;
		for (const Ready& program : ready) words = (std::max)(words, program.index + 2u);
		selection.groupWords.assign(words, 0u);
		uint64_t key = mainKey;
		for (const Ready& program : ready) {
			const uint32_t group = firstGroup + selection.programs++;
			selection.groupWords[program.index + 1u] = group;
			if (program.proxy) selection.groupWords[0] = group;
			selection.recipe.hitGroups.push_back({ program.library.hitGroup, program.library.library.shaders.front().exportName, "" });
			selection.recipe.libraries.push_back(program.library.library);
			key = Mix(key, std::wstring(program.library.hitGroup.begin(), program.library.hitGroup.end()));
		}
		selection.key = selection.programs != 0u ? key : 0u;
		return selection;
	}

	void PathTracePrograms::UploadGroups(const std::vector<uint32_t>& words) {
		while (m_groupCapacity < words.size()) m_groupCapacity *= 2u;
		std::vector<uint32_t> padded(m_groupCapacity, 0u);
		std::ranges::copy(words, padded.begin());
		m_groups->ReplaceData(std::move(padded));
	}

	void PathTracePrograms::Declare(org::PassBuilder& builder) {
		// The program host interface (BrProgramHostInterface.h).
		org::modules::ShaderInterfaceDeclarer(builder).Declare(&BrProgramHostInterface());
	}

} // namespace br::render
