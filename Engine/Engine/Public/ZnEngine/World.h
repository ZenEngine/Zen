#pragma once
#include <ZnMinimalCore/Math/Transform.h>
#include <memory>
#include <vector>

namespace zen
{
	class Actor;
	class Level;
	class RflClass;

	class World final
	{
	public:
		World() = default;
		~World();

		Actor* SpawnActor(RflClass* rflClass, Transform* transform);

		template<typename T>
		T* SpawnActor(RflClass* rflClass, const Vector3f& location, const Quaternion& rotation)
		{
			Transform transform{ location, rotation, Vector3f::One };
			return static_cast<T*>(SpawnActor(rflClass, *transform));
		}

		void DestroyActor(Actor* actorToDestroy);

		bool TryAddLevel(std::unique_ptr<Level>&& levelToAdd);

		void SetPersistentLevel(Level* const level) { _persistentLevel = level; }

	private:
		std::vector<std::unique_ptr<Level>> _levels{};
		Level* _persistentLevel{};
	};
}