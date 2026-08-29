#include <ZnUiCore/Paint/UiPaintContext.h>
#include <ZnUiCore/Widgets/UiCacheLayer.h>

namespace zen::ui
{
	namespace
	{
		[[nodiscard]] bool SameTransform(const UiTransform2D& a, const UiTransform2D& b) noexcept
		{
			return a.m00 == b.m00 && a.m01 == b.m01 && a.m10 == b.m10 && a.m11 == b.m11
				&& a.translation == b.translation;
		}
	}

	bool UiCacheLayer::CanReplay(const UiPaintContext& context) const noexcept
	{
		if (!_hasRecording || IsPaintCacheDirty())
		{
			return false;
		}
		// 記録は画面座標・不透明度込みなので、環境が 1 つでも違えば再生できない。
		const UiDrawList& outer{ const_cast<UiPaintContext&>(context).DrawList() };
		return SameTransform(outer.CurrentTransform(), _recordedTransform)
			&& outer.CurrentClipRect() == _recordedClip
			&& context.GetOpacity() == _recordedOpacity
			&& context.GetFontVersion() == _recordedFontVersion;
	}

	void UiCacheLayer::PaintBody(UiPaintContext& context)
	{
		UiDrawList& outer{ context.DrawList() };
		if (!CanReplay(context))
		{
			// 外側の変換・クリップ・不透明度を引き継いで自前の DrawList へ記録する。
			_recordedTransform = outer.CurrentTransform();
			_recordedClip = outer.CurrentClipRect();
			_recordedOpacity = context.GetOpacity();
			_recordedFontVersion = context.GetFontVersion();
			_cache.Reset(_recordedClip, _recordedTransform);
			_cachedViewportSlots.Reset();

			UiPaintContext inner{ _cache, context, &_cachedViewportSlots };
			UiOverlay::PaintBody(inner);

			_hasRecording = true;
			++_recordCount;
			ClearPaintCacheDirty();
			if (UiPaintStats* const stats{ context.Stats() })
			{
				++stats->recordedCacheLayers;
			}
		}
		else if (UiPaintStats* const stats{ context.Stats() })
		{
			++stats->replayedCacheLayers;
		}

		outer.Append(_cache);
		for (const UiViewportSlotItem& slot : _cachedViewportSlots)
		{
			context.AddViewportSlot(slot.viewportId, slot.rect);
		}
	}
}
