#pragma once
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnCore/Strings/String.h>

namespace zen
{
	/**
	 * 衝突形状の部品の基底です。寸法はローカルの値で持ち、物理の形状を作る時にエンティティのワールドスケールが掛かります。
	 * 形状を作った後のスケールの変更には追従しません
	 *
	 * @see Docs/Design/Collision.md
	 */
	ZNCLASS(RequireComponent = TransformComponent)
	class ZNENGINE_API ColliderComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		/** クエリ専用かどうかを返します。クエリ専用の形は押し返さず、レイ、オーバーラップ、接触の通知にだけ答えます */
		bool IsQueryOnly() const { return _queryOnly; }

		/** クエリ専用かどうかを設定します */
		void SetQueryOnly(bool queryOnly) { _queryOnly = queryOnly; MarkChanged(); }

		/**
		 * 重なりを通知するかどうかを返します。true の場合、この形に重なった相手の開始と終了が、固定ステップごとにゲームへ届きます。
		 * 相手の側に設定は要りません。相手になれるのは、衝突チャネルの関係が Overlap のものです
		 *
		 * @see Docs/Design/OverlapEvents.md
		 */
		bool IsNotifyingOverlaps() const { return _notifyOverlaps; }

		/** 重なりを通知するかどうかを設定します */
		void SetNotifyOverlaps(bool notify) { _notifyOverlaps = notify; MarkChanged(); }

		/**
		 * 衝突プリセットの名前を取得します。空でない場合は、プロジェクト設定のその名前のプリセットを使い、
		 * 種別チャネルと応答表は無視されます。空の場合は、種別チャネルと応答表をそのまま使います
		 *
		 * @see Docs/Design/CollisionChannels.md
		 */
		const String& GetCollisionPreset() const { return _collisionPreset; }

		/** 衝突プリセットの名前を設定します */
		void SetCollisionPreset(StringView preset) { _collisionPreset = String{ preset }; MarkChanged(); }

		/** 種別チャネルを取得します。0 から 31 の値で、既定は 0 です */
		uint8_t GetObjectChannel() const { return _objectChannel; }

		/** 種別チャネルを設定します */
		void SetObjectChannel(uint8_t channel) { _objectChannel = channel; MarkChanged(); }

		/**
		 * 応答表を取得します。32 個のチャネルごとに 2 ビットを使い、0 が Ignore、1 が Overlap、2 が Block です。
		 * 既定は全部のチャネルが Block です
		 */
		uint64_t GetCollisionResponses() const { return _collisionResponses; }

		/** 応答表を設定します */
		void SetCollisionResponses(uint64_t responses) { _collisionResponses = responses; MarkChanged(); }

	private:
		ZNPROPERTY()
		bool _queryOnly{ false };

		ZNPROPERTY()
		bool _notifyOverlaps{ false };

		ZNPROPERTY()
		String _collisionPreset{};

		ZNPROPERTY()
		uint8_t _objectChannel{ 0 };

		ZNPROPERTY()
		uint64_t _collisionResponses{ 0xAAAAAAAAAAAAAAAAull };
	};
}
