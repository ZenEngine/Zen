#pragma once
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnCore/Strings/String.h>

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

		/**
		* 重なりの通知(Docs/Design/OverlapEvents.md): true = この形を**受け手**にし、重なった相手(Collider・仮想キャラクター)の
		* Begin / End を固定ステップごとにゲーム(C# の OnOverlapBegin / OnOverlapEnd)へ届ける。相手の側に設定は要らない。
		* 相手になれるのは衝突チャネルの関係が Overlap のもの(クエリ専用の形は押し返さないので Block も Overlap として読む)。
		*/
		[[nodiscard]] bool NotifyOverlaps() const noexcept { return _notifyOverlaps; }
		void SetNotifyOverlaps(bool notify) noexcept { _notifyOverlaps = notify; MarkChanged(); }

		/** 衝突プリセット名(空 = カスタム。CollisionChannels.md)。 */
		[[nodiscard]] const String& CollisionPreset() const noexcept { return _collisionPreset; }
		void SetCollisionPreset(StringView preset) { _collisionPreset = String{ preset }; MarkChanged(); }
		/** 種別チャネル(0..31。プリセットが空のときだけ使う)。 */
		[[nodiscard]] uint8_t ObjectChannel() const noexcept { return _objectChannel; }
		void SetObjectChannel(uint8_t channel) noexcept { _objectChannel = channel; MarkChanged(); }
		/** 応答表(32 チャネル × 2bit。プリセットが空のときだけ使う)。 */
		[[nodiscard]] uint64_t CollisionResponses() const noexcept { return _collisionResponses; }
		void SetCollisionResponses(uint64_t responses) noexcept { _collisionResponses = responses; MarkChanged(); }

	private:
		ZNPROPERTY()
		bool _queryOnly{ false };
		ZNPROPERTY()
		bool _notifyOverlaps{ false };

		//--- 衝突チャネル(Docs/Design/CollisionChannels.md)。UE の Collision Presets / Object Type / Collision Responses と同形。
		//    preset が空でなければプロジェクト設定(WorldGameSettings::collisionPresets)のその名前を使い、下の 2 値は無視される
		//    (プリセットを直せば全配置に効く)。空 = カスタム(objectChannel + responses をそのまま使う)。
		//    responses = 32 チャネル × 2bit(0 Ignore / 1 Overlap / 2 Block)。既定 = チャネル 0(WorldStatic)・全 Block。 ---
		ZNPROPERTY()
		String _collisionPreset{};
		ZNPROPERTY()
		uint8_t _objectChannel{ 0 };
		ZNPROPERTY()
		uint64_t _collisionResponses{ 0xAAAAAAAAAAAAAAAAull };
	};
}
