#include <ZnEngine/Gameplay/WorldGameSettings.h>

namespace zen
{
	ZEN_BEGIN_REFLECT_CLASS(WorldGameSettings)
	ZEN_END_REFLECT(WorldGameSettings)

	WorldGameSettings::WorldGameSettings(World& world) noexcept
		: WorldSubsystem{ world }
	{
	}

	WorldGameSettings::~WorldGameSettings() = default;

	void WorldGameSettings::CopyFrom(const WorldGameSettings& other)
	{
		launchExperience = other.launchExperience;
		levelExperience = other.levelExperience;
		projectExperience = other.projectExperience;
		projectDefaultRules = other.projectDefaultRules;
	}
}
