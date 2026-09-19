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
	public:
		/**
		* クエリ専用(Collision.md D12): 押し返さず、レイ/オーバーラップ/接触通知にだけ答える。
		* 同エンティティの queryOnly な形状は solid とは**別ボディ**(Sensor + Query レイヤ)に集まる
		* (Jolt の Sensor はボディ単位で応答を止めるため、同居させると使い分けられない)。
		*/
		[[nodiscard]] bool IsQueryOnly() const noexcept { return _queryOnly; }
		void SetQueryOnly(bool queryOnly) noexcept { _queryOnly = queryOnly; MarkChanged(); }

	private:
		ZNPROPERTY()
		bool _queryOnly{ false };
	};
}
