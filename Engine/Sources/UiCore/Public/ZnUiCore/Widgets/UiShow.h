#pragma once

#include <ZnUiCore/Signals/UiLifetimeScope.h>
#include <ZnUiCore/Widgets/UiContentWidget.h>

namespace zen::ui
{
	/**
	* 条件マウントの境界(単一子)。
	*
	* 表示中だけ子をマウントする。子の effect は UiShow 所有のスコープに入り、非表示で全て外れる。
	* 子ウィジェット自体は保持され続けるので、再表示では同じ identity のまま再マウントされる。
	* 非表示中はレイアウト上もゼロサイズ(collapsed)。
	*
	* フェード: `.Transition(UiShow::kOpacityProperty, duration, easing)` を宣言すると、
	* 表示は不透明度 0→1、非表示は 1→0 の中断可能遷移になり、退場中はマウント・レイアウトを
	* 維持したまま描画だけ薄くなる(完了時に UiRoot 経由で遅延 unmount)。
	*
	* 中身の所有(構築時に一度だけ・データの子 = 中身)は UiContentWidget。**寿命はここが持つ**: 列挙(GetChildren)は
	* 表示中だけ中身を返し、マウントは既定の再帰を使わず _childScope で自分が行う。保存は表示状態に依らない(基底の
	* GetDataChildren)。
	*/
	ZNCLASS()
	class ZNUICORE_API UiShow final : public UiContentWidget
	{
		ZEN_REFLECT_BODY()
	public:
		static constexpr UiPropertyId kOpacityProperty{ 1 };

		UiShow()
		{
			_opacity.SetImmediate(1.0f);
		}

		[[nodiscard]] UiSlotFields GetChildSlotFields() const noexcept override { return UiSlotFields::Margin; }

		/** 表示状態を切り替える(通常は Show() ビルダーの条件 binding が呼ぶ)。 */
		void SetShown(bool shown);
		[[nodiscard]] bool IsShown() const noexcept { return _shown; }

		/** paint / hit-test / mount 用: 表示中(退場フェード中を含む)のみ中身を返す。 */
		[[nodiscard]] UiChildList GetChildren() const noexcept override
		{
			return IsPresent() ? UiContentWidget::GetChildren() : UiChildList{};
		}

		[[nodiscard]] float GetPaintOpacity() const noexcept override { return _opacity.AsFloat(); }

		//--- UiRoot 用(退場フェードの完了処理)

		[[nodiscard]] bool IsHideFadeFinished() const noexcept { return !_opacity.IsAnimating(); }
		void CompleteDeferredHide();

	protected:
		[[nodiscard]] Vector2f MeasureContent(const UiConstraints& constraints) override;
		void ArrangeContent(const UiRect& finalRect) override;

		// 子のマウントは表示状態と連動して自分で管理する(既定の再帰は使わない)。
		void OnMounted() override;
		void MountChildren(UiRoot& root, UiMountScope& scope) override;
		void UnmountChildren() override;

	private:
		/** 表示中 or 退場フェード中(レイアウト/描画/子の列挙が生きている状態)。 */
		[[nodiscard]] bool IsPresent() const noexcept { return _shown || _pendingHide; }

		void MountChild();
		void UnmountChild();

		UiMountScope _childScope;
		UiAnimatedValue _opacity{ 1 };
		bool _shown{ false };
		bool _pendingHide{ false };
	};
}
