#include <ZnEngine/Subsystems/EngineSubsystem.h>

namespace zen
{
	EngineSubsystem::EngineSubsystem(Engine& engine) noexcept
		: _engine{ engine }
	{
	}

	EngineSubsystem::~EngineSubsystem() = default;

	void EngineSubsystem::DeclareDependencies([[maybe_unused]] EngineSubsystemDependencyBuilder& builder) const
	{
	}

	void EngineSubsystem::Initialize([[maybe_unused]] EngineSubsystemCollection& collection)
	{
	}

	void EngineSubsystem::Deinitialize()
	{
	}
}
