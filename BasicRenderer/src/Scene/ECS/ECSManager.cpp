#include "Scene/ECS/ECSManager.h"

#include "BasicRenderer/Scene/Components.h"

#include <cstdlib>
#include <string_view>

void ECSManager::Initialize() {
	br::scene::SceneWorldManager::GetInstance().Initialize([](flecs::world& world) {
		world.component<Components::ActiveScene>().add(flecs::Exclusive);

		flecs::entity game = world.pipeline()
			.with(flecs::System)
			.build();
		world.set<Components::GameScene>({ game });

		FlecsStatsImport(world);

		// The flecs REST server (port 27750, for the flecs explorer) only when BR_FLECS_REST=1. On by default, every renderer
		// process listened on that port, and since the world is released at renderer cleanup (Renderer::Cleanup) its shutdown
		// joined the server thread while it sat in accept(), which closing the socket does not wake on Windows: the SARP host
		// hung at exit until something connected.
		if (const char* rest = std::getenv("BR_FLECS_REST"); rest && std::string_view(rest) == "1") {
			world.set<flecs::Rest>({});
		}

		world.set_threads(8);
	});
}

void ECSManager::Cleanup()
{
	m_renderPhaseEntities.clear();
	br::scene::SceneWorldManager::GetInstance().Cleanup();
}

