#pragma once

#include <ZnUiCore/Paint/UiDrawList.h>
#include <ZnUiCore/UiCoreApi.h>
#include <ZnUiCore/UiViewportSlotItem.h>
#include <ZnCore/Containers/Array.h>

namespace zen::ui
{
	class IUiFontProvider;

	/** 1回の paint(UiRoot::PaintIfNeeded)の統計。ui.stats 等の観測用。 */
	struct UiPaintStats final
	{
		uint32_t recordedCacheLayers{ 0 };	// 今回記録し直した境界の数
		uint32_t replayedCacheLayers{ 0 };	// 記録済みを再生した境界の数
	};

	/**
	* paint 走査のコンテキスト。「現在の DrawList」はここが持つ
	* (UiRoot 固定所有にしない=UiCacheLayer が自前の DrawList で部分木を記録するときに差し替える)。
	*/
	class UiPaintContext final
	{
	public:
		UiPaintContext(UiDrawList& drawList, IUiFontProvider* fontProvider,
			TArray<UiViewportSlotItem>* viewportSlots = nullptr) noexcept
			: _drawList{ &drawList }
			, _fontProvider{ fontProvider }
			, _viewportSlots{ viewportSlots }
		{
		}

		/** 部分木記録用: 外側コンテキストの環境(不透明度・フォント世代・統計)を引き継いだ子コンテキスト。 */
		UiPaintContext(UiDrawList& drawList, const UiPaintContext& outer, TArray<UiViewportSlotItem>* viewportSlots) noexcept
			: _drawList{ &drawList }
			, _fontProvider{ outer._fontProvider }
			, _viewportSlots{ viewportSlots }
			, _stats{ outer._stats }
			, _opacity{ outer._opacity }
			, _fontVersion{ outer._fontVersion }
		{
		}

		[[nodiscard]] UiDrawList& DrawList() noexcept { return *_drawList; }
		[[nodiscard]] IUiFontProvider* FontProvider() const noexcept { return _fontProvider; }

		/** 統計の収集先(UiRoot が設定。null = 収集しない)。 */
		void SetStats(UiPaintStats* stats) noexcept { _stats = stats; }
		[[nodiscard]] UiPaintStats* Stats() const noexcept { return _stats; }

		/** paint 開始時点のグリフキャッシュ世代(UiCacheLayer が記録の有効性判定に使う)。 */
		void SetFontVersion(const uint32_t version) noexcept { _fontVersion = version; }
		[[nodiscard]] uint32_t GetFontVersion() const noexcept { return _fontVersion; }

		/**
		* シーン viewport 合成項目を発行する(UiViewportSlot の PaintContent が呼ぶ)。
		* 発行順(paint 走査順=木順)がそのまま合成の重なり順になる。
		* 収集先未設定(単体 paint テスト等)は no-op。
		*/
		void AddViewportSlot(const uint64_t viewportId, const UiRect& rect)
		{
			if (_viewportSlots != nullptr)
			{
				_viewportSlots->Add(UiViewportSlotItem{ viewportId, rect });
			}
		}

		//--- グループ不透明度(UiShow のフェード等。乗算合成)

		void PushOpacity(const float opacity) noexcept { _opacity *= opacity; }
		void PopOpacity(const float opacity) noexcept { _opacity = opacity > 0.0f ? _opacity / opacity : 1.0f; }
		[[nodiscard]] float GetOpacity() const noexcept { return _opacity; }

		/** 現在の不透明度を色へ適用する(PaintContent は色をこれ経由で発行する)。 */
		[[nodiscard]] uint32_t ApplyOpacity(const uint32_t rgba8) const noexcept
		{
			if (_opacity >= 1.0f)
			{
				return rgba8;
			}
			const uint32_t alpha{ static_cast<uint32_t>(static_cast<float>(rgba8 >> 24) * (_opacity < 0.0f ? 0.0f : _opacity)) };
			return (rgba8 & 0x00FFFFFFu) | (alpha << 24);
		}

	private:
		UiDrawList* _drawList;
		IUiFontProvider* _fontProvider;
		TArray<UiViewportSlotItem>* _viewportSlots{ nullptr }; // 収集先(UiRoot 所有・非所有参照。null = 収集しない)
		UiPaintStats* _stats{ nullptr };
		float _opacity{ 1.0f };
		uint32_t _fontVersion{ 0 };
	};
}
