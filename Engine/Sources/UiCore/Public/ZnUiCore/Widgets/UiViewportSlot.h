#pragma once

#include <ZnUiCore/Widgets/UiLeafWidget.h>

#include <cstdint>

namespace zen::ui
{
	/**
	* シーン viewport の合成先スロット。**矩形の真実を UI layout に置く**ためのウィジェットで、
	* 自身はピクセルを描かず、paint 時に arranged 矩形を `UiViewportSlotItem` として発行する
	* (シーンは GameUi 層より下=Composite パスで合成されるため「透明な穴」は自動で成立する)。
	*
	* - viewport は UiCore に不透明な 64bit id で持つ(Engine の ViewportId の raw。解決は合成ルート)
	* - 可視性は既定の SelfHitTestInvisible のまま=**自身は入力を消費しない**。空き領域の入力は
	*   後段(ViewportClientList)へ素通りしてカメラ操作になり、子に置いた HUD はその矩形だけ消費する
	* - サイズ/位置はアンカー+SetPreferredSize で決める(メイン=Fill、プレビュー小窓=点アンカー等)
	*/
	ZNCLASS()
	class ZNUICORE_API UiViewportSlot final : public UiLeafWidget
	{
		ZEN_REFLECT_BODY()
	public:
		void SetViewportId(const uint64_t viewportId) noexcept { _viewportId = viewportId; }
		[[nodiscard]] uint64_t GetViewportId() const noexcept { return _viewportId; }

	protected:
		void PaintContent(UiPaintContext& context) override;

	private:
		uint64_t _viewportId{ 0 }; // Engine ViewportId の raw(0 = 未設定で発行しない)
	};
}
