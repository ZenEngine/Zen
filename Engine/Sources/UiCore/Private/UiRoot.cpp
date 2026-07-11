#include <ZnCore/AssertionMacros.h>
#include <ZnUiCore/Paint/UiPaintContext.h>
#include <ZnUiCore/Text/UiFontProvider.h>
#include <ZnUiCore/UiRoot.h>
#include <ZnUiCore/Widgets/UiShow.h>
#include <ZnUiCore/Widgets/UiWidget.h>

namespace zen::ui
{
	UiRoot::~UiRoot()
	{
		if (_content != nullptr)
		{
			_contentScope.Reset();
			_content->Unmount();
		}
	}

	void UiRoot::SetContent(std::unique_ptr<UiWidget> content)
	{
		// 誤用検出: SetContent はマウント境界の全再構築(画面遷移)。連続フレームで呼ばれている
		// なら宣言層を毎フレーム再実行している(このフレームワークに diff は無い)。
		ZEN_ASSERT(_lastSetContentFrame == kNoFrame || _frameNumber > _lastSetContentFrame + 1);
		_lastSetContentFrame = _frameNumber;

		if (_content != nullptr)
		{
			// effect(binding)を先に殺してから unmount → 破棄。
			_contentScope.Reset();
			_content->Unmount();
			_content.reset();
		}

		_content = std::move(content);
		if (_content != nullptr)
		{
			_content->Mount(*this, _contentScope);
			_content->InvalidateLayout();
		}
		RequestRepaint();
	}

	void UiRoot::SetViewportSize(const Vector2f size)
	{
		if (_viewportSize == size)
		{
			return;
		}
		_viewportSize = size;
		_viewportDirty = true;
		RequestRepaint();
	}

	void UiRoot::UpdateLayout()
	{
		if (_content == nullptr)
		{
			return;
		}
		if (!_viewportDirty && !_content->NeedsLayout())
		{
			return;	// 定常フレーム: 何もしない
		}
		_content->Measure(UiConstraints::Tight(_viewportSize));
		_content->Arrange(UiRect{ Vector2f{}, _viewportSize });
		_viewportDirty = false;
	}

	void UiRoot::TickAnimations(const float deltaSeconds)
	{
		_animationClock.Tick(deltaSeconds);

		// 退場フェードが終わった UiShow の遅延 unmount を確定する(後ろから=SwapRemove 安全)。
		for (std::size_t i{ _pendingHides.Num() }; i-- > 0;)
		{
			UiShow* const show{ _pendingHides[i] };
			if (show->IsHideFadeFinished())
			{
				_pendingHides.SwapRemove(i);
				show->CompleteDeferredHide();
			}
		}
	}

	void UiRoot::RequestDeferredHide(UiShow& show)
	{
		_pendingHides.AddUnique(&show);
	}

	void UiRoot::CancelDeferredHide(UiShow& show) noexcept
	{
		for (std::size_t i{ 0 }; i < _pendingHides.Num(); ++i)
		{
			if (_pendingHides[i] == &show)
			{
				_pendingHides.SwapRemove(i);
				return;
			}
		}
	}

	bool UiRoot::PaintIfNeeded(UiDrawList& drawList)
	{
		if (_content == nullptr || !ConsumeRepaintRequest())
		{
			return false;
		}
		const uint32_t fontVersionBefore{ _fontProvider != nullptr ? _fontProvider->GetGlyphCacheVersion() : 0u };
		drawList.Reset(UiRect{ Vector2f{}, _viewportSize });
		UiPaintContext context{ drawList, _fontProvider };
		_content->Paint(context);
		// 描画中にグリフキャッシュ世代が変わった(後から描いたテキストがアトラスを成長させた)なら、
		// 先に描いたテキストの UV が古い。次フレームで再記録する(グリフ確保済みなので収束する)。
		if (_fontProvider != nullptr && _fontProvider->GetGlyphCacheVersion() != fontVersionBefore)
		{
			RequestRepaint();
		}
		return true;
	}
}
