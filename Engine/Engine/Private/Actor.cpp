#include <ZnEngine/Actor.h>
#include <ZnEngine/World.h>
#include <ZnEngine/Level.h>

namespace zen
{
	void Actor::Destroy()
	{
		if (World* const world = GetWorld())
		{
			world->DestroyActor(this);
		}
	}

	void Actor::AddInstanceComponent(ActorComponent* component)
	{
		for (const ActorComponent* const comp : _components)
		{
			if (comp == component)
			{
				return;
			}
		}
		_components.emplace_back(component);
	}

	World* Actor::GetWorld() const
	{
		if (Level* const level = GetLevel())
		{
			return level->GetWorld();
		}
		return nullptr;
	}

	Level* Actor::GetLevel() const
	{
		return _owningLevel;
	}
}

