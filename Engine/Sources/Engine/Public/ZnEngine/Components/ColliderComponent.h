#pragma once
#include <ZnEngine/Entity/EntityComponent.h>

namespace zen
{
	/**
	* 衝突形状コンポーネントの基底(純データ)。派生 = Box/Sphere/Capsule。
	* 寸法はローカル値で持ち、結線層(WorldPhysicsAttachment)がエンティティのワールドスケールを
	* 掛けて物理形状を作る(形状生成後のスケール変更は MVP では追従しない)。
	*/
	ZNCLASS(RequireComponent = TransformComponent)
	class ZNENGINE_API ColliderComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	};
}
