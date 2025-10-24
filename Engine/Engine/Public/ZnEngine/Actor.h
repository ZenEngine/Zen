#pragma once
#include <ZnEngine/Object.h>
#include <ZnMinimalCore/Containers/SlotMap.h>
#include <vector>

namespace zen
{
	class ActorComponent;
	class World;
	class Level;

	class Actor : public Object
	{
	public:
		[[nodiscard]] bool IsValid() const { return true; }

		virtual void BeginPlay() {}
		virtual void EndPlay() {}
		virtual void Tick() {}

		void Destroy();

		void AddInstanceComponent(ActorComponent* component);

		World* GetWorld() const;
		Level* GetLevel() const;

		// システム用
		void SetOwningLevelInternal(Level* level) { _owningLevel = level; }

	private:
		Level* _owningLevel{};
		ActorComponent* _rootComponent{};
		std::vector<ActorComponent*> _components{};
	};
}