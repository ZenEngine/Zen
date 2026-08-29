#pragma once

#include <ZnUiCore/Paint/UiDrawList.h>
#include <ZnUiCore/UiViewportSlotItem.h>
#include <ZnUiCore/Widgets/UiOverlay.h>

namespace zen::ui
{
	/**
	* 部分木 paint cache の境界(配置は UiOverlay と同じ=子はアンカー重ね合わせ)。
	*
	* - 配下の記録結果(UiDrawList)を自前で保持し、clean なら UiRoot の paint に**連結するだけ**
	*   (配下のウィジェットは歩かない)。dirty なら自前の DrawList へ記録し直してから連結する。
	* - dirty 化は UiWidget::InvalidatePaint / InvalidateLayout / Arrange が「自分を含む祖先の全境界」に
	*   対して行う(入れ子の外側境界は内側の再生結果を自分の記録に含むため)。
	* - 記録は画面座標(外側の変換適用済み)・外側の不透明度込みで行うので、再生できるのは
	*   **記録時と同じ 変換 / クリップ / 不透明度 / グリフキャッシュ世代** のときだけ。どれかが違えば
	*   自動で記録し直す(祖先の演出アニメが境界を跨いでも絵は壊れない。速くならないだけ)。
	* - UiViewportSlot の合成項目は記録時に取り込み、再生時に再発行する(矩形の真実は UI layout)。
	* - 置き場所の目安: ドックの各ペイン、ツリー/リストのビューポート、ポップアップ、ツールチップ。
	*   細かすぎる境界(行ごと等)はメモリと連結コストが割に合わない。
	*/
	ZNCLASS()
	class ZNUICORE_API UiCacheLayer final : public UiOverlay
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] bool IsPaintCacheBoundary() const noexcept override { return true; }

		/** 記録済み DrawList(テスト/診断用)。 */
		[[nodiscard]] const UiDrawList& GetCachedDrawList() const noexcept { return _cache; }

		/** 記録し直した回数(テスト/診断用)。 */
		[[nodiscard]] uint32_t GetRecordCount() const noexcept { return _recordCount; }

	protected:
		void PaintBody(UiPaintContext& context) override;

	private:
		[[nodiscard]] bool CanReplay(const UiPaintContext& context) const noexcept;

		UiDrawList _cache;
		TArray<UiViewportSlotItem> _cachedViewportSlots;
		// 記録時の環境(一致するときだけ再生できる)。
		UiTransform2D _recordedTransform{};
		UiRect _recordedClip{};
		float _recordedOpacity{ 1.0f };
		uint32_t _recordedFontVersion{ 0 };
		uint32_t _recordCount{ 0 };
		bool _hasRecording{ false };
	};
}
