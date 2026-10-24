#include <ZnEngine/Entity/WorldSubsystem.h>

namespace zen
{
	WorldSubsystem::WorldSubsystem(World& world) noexcept
		: _world{ world }
	{
	}

	WorldSubsystem::~WorldSubsystem() = default;

	void WorldSubsystem::DeclareDependencies([[maybe_unused]] WorldSubsystemDependencyBuilder& builder) const
	{
	}

	void WorldSubsystem::Initialize([[maybe_unused]] WorldSubsystemCollection& collection)
	{
	}

	void WorldSubsystem::Deinitialize()
	{
	}

	void WorldSubsystem::BeginPlay()
	{
	}

	void WorldSubsystem::EndPlay()
	{
	}
}
