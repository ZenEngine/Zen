#pragma once
#include <ZnEngine/Object.h>
namespace zen
{
	class Actor;
	class ActorComponent : public Object
	{
	public:
		virtual ~ActorComponent() = default;

		void Destroy();

	private:
		Actor* _owner{ nullptr };
	};
}