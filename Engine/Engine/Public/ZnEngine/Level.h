#pragma once
#include <ZnMinimalCore/Containers/SlotMap.h>
#include <vector>

namespace zen
{
	class Actor;
	class World;

	class Level
	{
	public:
		Level() = default;
		~Level();

		// (Engine用) Worldから呼び出しようの内部関数。アプリ側では呼び出し禁止。
		void AddActorInternal(Actor* actorToAdd);

		// (Engine用) Worldから呼び出し用の内部関数。アプリ側では呼び出し禁止。
		// アプリ側ではActor->Destroy();を使用してください。
		void RemoveActorInternal(Actor* actorToAdd);

		World* GetWorld() const { return _owningWorld; }

	private:
		World* _owningWorld{};
		std::vector<Actor*> _actors{};
	};
}