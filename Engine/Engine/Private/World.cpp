#include <ZnEngine/World.h>
#include <ZnEngine/Level.h>
#include <ZnEngine/Actor.h>
#include <ZnEngine/ObjectGlobals.h>
#include <utility>

namespace zen
{
	World::~World()
	{
	}

	Actor* World::SpawnActor(RflClass* rflClass, Transform* transform)
	{
		if (!rflClass)
		{
			return nullptr;
		}

		if (!_persistentLevel)
		{
			return nullptr;
		}

		if (transform)
		{

		}
		
		// 所有権はLevel側で行いメモリの開放はLevelのunique_ptrで管理します.
		// slot_map.emplaceの戻り値がアドレスではなく、keyであるためです。
		Actor* actor{ NewObject<Actor>(rflClass) };
		_persistentLevel->AddActorInternal(actor);
		return actor;
	}

	void World::DestroyActor(Actor* actorToDestroy)
	{
		if (Level* level = actorToDestroy->GetLevel())
		{
			level->RemoveActorInternal(actorToDestroy);
		}
	}

	bool World::TryAddLevel(std::unique_ptr<Level>&& levelToAdd)
	{
		if (!levelToAdd)
		{
			return false;
		}

		for (const std::unique_ptr<Level>& level : _levels)
		{
			if (levelToAdd == level)
			{
				return false;
			}
		}

		_levels.emplace_back(std::move(levelToAdd));
		return true;
	}
}