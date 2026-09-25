#include <ZnEngine/Gameplay/WorldGameplayGate.h>

#include <ZnEngine/Entity/World.h>

namespace zen
{
	ZEN_BEGIN_REFLECT_CLASS(WorldGameplayGate)
	ZEN_END_REFLECT(WorldGameplayGate)

	WorldGameplayGate::WorldGameplayGate(World& world) noexcept
		: WorldSubsystem{ world }
	{
	}

	WorldGameplayGate::~WorldGameplayGate() = default;

	bool IsGameplayOpen(const World& world) noexcept
	{
		const WorldGameplayGate* const gate{ world.Subsystems().Get<WorldGameplayGate>() };
		return gate == nullptr || gate->IsOpen();
	}
}
