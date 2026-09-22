#pragma once
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Assets/ResAnimClip.h>
#include <utility>

namespace zen
{
	/**
	* 単一クリップ再生の設定(**シリアライズデータのみ**)。再生時刻・GraphInstance・Controller の
	* action スロット等のランタイム状態は WorldAnimationAttachment がエンティティ毎に所有する
	* (hot-reload/undo に強い。物理の WorldPhysicsAttachment と同じ分担)。
	* ブレンド/ステートマシンは AnimGraphInstance の差し替えで載る(このコンポーネントは既定クリップの入口)。
	*/
	ZNCLASS(DisallowMultiple, AddComponentMenu = "Animation/Animation") // 1 Entity = 1 再生系(ポーズの書き先が 1 つ)
	class ZNENGINE_API AnimationComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:

		[[nodiscard]] const TResourcePtr<ResAnimClip>& Clip() const noexcept { return _clip; }
		void SetClip(TResourcePtr<ResAnimClip> clip) noexcept { _clip = std::move(clip); MarkChanged(); } // 解決書き戻し用
		[[nodiscard]] float Rate() const noexcept { return _rate; }
		[[nodiscard]] bool Loop() const noexcept { return _loop; }
		[[nodiscard]] bool Playing() const noexcept { return _playing; }
		/** ルートモーション(キャラ空間デルタ)を entity transform へ適用するか(既定 off)。 */
		[[nodiscard]] bool ApplyRootMotion() const noexcept { return _applyRootMotion; }

	private:
		ZNPROPERTY()
		TResourcePtr<ResAnimClip> _clip{ nullptr };

		ZNPROPERTY()
		float _rate{ 1.0f };

		ZNPROPERTY()
		bool _loop{ true };

		ZNPROPERTY()
		bool _playing{ true };

		ZNPROPERTY()
		bool _applyRootMotion{ false };
	};
}
