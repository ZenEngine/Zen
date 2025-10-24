#include <ZnEngine/Level.h>
#include <ZnEngine/Actor.h>
#include <utility>

namespace zen
{
	Level::~Level()
	{
	}

	void Level::AddActorInternal(Actor* actorToAdd)
	{
		if (actorToAdd)
		{
			_actors.push_back(actorToAdd);
			actorToAdd->SetOwningLevelInternal(this);
		}	
	}

	void Level::RemoveActorInternal(Actor* actorToAdd)
	{
	}
}


