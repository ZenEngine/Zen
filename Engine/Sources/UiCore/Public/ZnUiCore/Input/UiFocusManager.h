#pragma once

#include <ZnUiCore/Input/UiEvents.h>
#include <ZnUiCore/UiCoreApi.h>
#include <ZnUiCore/Widgets/UiWidget.h>	// UiWidgetHandle(ハンドル経由の SetFocus)

namespace zen::ui
{

	/**
	* キーボード/ゲームパッドのフォーカスの単一の真実源(UiRoot が1個持つ)。
	*
	* MVP のナビゲーション: focusable な可視ウィジェットをツリー順に並べ、
	* Up/Left=前、Down/Right=次(端は wrap)。Accept はフォーカス中ウィジェットの OnNavAccept。
	* 方向つき2次元ナビ(最近傍探索)は後続。
	*/
	class ZNUICORE_API UiFocusManager final
	{
	public:
		void SetFocus(UiWidget* widget);

		/** ハンドル経由(遅延 callback 等からの安全な指定。破棄済みなら何もしない)。 */
		void SetFocus(const UiWidgetHandle handle) { SetFocus(UiWidget::Resolve(handle)); }

		[[nodiscard]] UiWidget* GetFocused() const noexcept { return _focused; }

		/** contentRoot 配下の focusable を対象にナビゲーションを実行する(Next/Prev=Tab 順=ツリー順)。 */
		void Navigate(UiNavAction action, UiWidget* contentRoot);

		/** contentRoot 配下の最初の focusable にフォーカスする(無ければ何もしない)。 */
		void FocusFirst(UiWidget* contentRoot);

		/** widget(unmount/破棄)がフォーカス中なら外す。 */
		void ClearIfFocused(UiWidget& widget) noexcept;

	private:
		UiWidget* _focused{ nullptr };
	};
}
