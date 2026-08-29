#pragma once

#include <ZnUiCore/Widgets/UiWidget.h>

namespace zen
{
	class UiSystem;

	/**
	* ゲームUI(ZnUiCore)の Inspector Lite(ImGui)。`ui.inspector` で表示。
	*
	* 見せるもの: ウィジェットツリー(型・handle・mounted・visibility)、選択中の矩形/望むサイズ/dirty bit/
	* paint cache 境界、フォーカス・最上位モーダル・ポップアップ数、root の paint 統計、追加窓のサーフェス。
	* 選択は UiWidgetHandle で保持する(生ポインタは描画フレーム内でしか触らない=Inspector 自身が UAF を作らない)。
	* dirty 理由・signal 依存・lifetime owner の可視化は各基盤の実装時に足す(完全版)。
	*/
	class UiWidgetInspector final
	{
	public:
		void Draw(UiSystem& uiSystem, bool* open);

		[[nodiscard]] ui::UiWidgetHandle GetSelected() const noexcept { return _selected; }

	private:
		void DrawRoot(const char* label, ui::UiRoot& root, float contentScale);
		void DrawTree(ui::UiWidget& widget, ui::UiRoot& root, int depth);
		void DrawSelectedDetails(ui::UiRoot& root, float contentScale);

		ui::UiWidgetHandle _selected{};
		ui::UiWidgetHandle _hovered{};	// ツリー行のホバー(矩形ハイライト)
		char _filter[64]{};
		bool _highlight{ true };
		bool _showCollapsed{ true };
	};
}
