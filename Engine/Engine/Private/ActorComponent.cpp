#include <ZnEngine/ActorComponent.h>


namespace zen
{
	void ActorComponent::Destroy()
	{
		MarkPendingKill();
	}
}

