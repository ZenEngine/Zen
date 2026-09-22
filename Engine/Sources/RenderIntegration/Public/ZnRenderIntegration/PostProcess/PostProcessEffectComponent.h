#pragma once
#include <ZnRenderIntegration/RenderIntegrationApi.h>
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnRenderer/PostProcess/PostProcessSnapshot.h>

/**
* ポストプロセス Effect のオーサリング用コンポーネントの基底(各 Effect は同ディレクトリの XxxEffect.h)(Docs/Design/PostProcessVolume.md / PostProcessRegistry.md)。
*
* 1 Effect = 1 コンポーネント。同じ Entity に付いた**アンカー**(PostProcessVolume か CameraComponent)の種類で役割が決まる:
*   Volume と同居 → その Volume のレイヤ(距離 × Weight × Priority で効く)
*   Camera と同居 → そのカメラのレイヤ(そのカメラで描く View にだけ、Volume 群の後に効く)
* Effect 自身は「どちら用か」を持たない(付け先を見れば分かる)。アンカーの無い Effect は何もしない。
*
* 値は Renderer と同じ Params struct(`override_<項目名>` の bool : 1 + BlendOverridden)をそのまま持つ。
* Game 側と Render 側で型を分けない = 結線は代入 1 つ。エディタは反射で Params を入れ子 struct として展開する。
*
* Renderer の Params を持つので置き場所は橋の層(RenderIntegration。O3DE の AtomLyIntegration と同じ配置)。
* Params を持たない PostProcessVolume(形状・Priority・Weight)は Engine のまま。
*/
namespace zen
{
	/** 全 Effect の基底。active = この Effect を合成に参加させるか(false = 下位の設定がそのまま通る。値の enabled とは別)。 */
	ZNCLASS()
	class ZNRENDERINTEGRATION_API PostProcessEffectComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] bool IsActive() const noexcept { return _active; }
		void SetActive(const bool active) noexcept { _active = active; MarkChanged(); }

		/** 自分の Params の slot(PostProcessRegistry)。未登録 = -1(binder が無視する)。 */
		[[nodiscard]] virtual int32_t ParamsSlot() const noexcept = 0;
		/** 自分の Params(Override フラグ込み)を layer の該当 slot へ代入する(型付き。binder が同期点で呼ぶ)。 */
		virtual void ApplyTo(PostProcessSnapshot& layer) const = 0;

	private:
		ZNPROPERTY() bool _active{ true };
	};
}
