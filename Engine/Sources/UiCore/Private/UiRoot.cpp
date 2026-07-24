#include <ZnCore/Math/Vector2.h>
#include <ZnUiCore/Layout/UiLayoutTypes.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnUiCore/Paint/UiPaintContext.h>
#include <ZnUiCore/Text/UiFontProvider.h>
#include <ZnUiCore/UiRoot.h>
#include <ZnUiCore/Widgets/UiShow.h>
#include <ZnUiCore/Widgets/UiWidget.h>
#include <cstdint>
#include <memory>
#include <utility>
#include <cstddef>

namespace zen::ui
{
	UiRoot::~UiRoot()
	{
		for (uint32_t layer{ 0 }; layer < kLayerCount; ++layer)
		{
			if (_layers[layer] != nullptr)
			{
				_layerScopes[layer].Reset();
				_layers[layer]->Unmount();
			}
		}
	}

	void UiRoot::SetLayer(const uint32_t layer, std::unique_ptr<UiWidget> content)
	{
		ZEN_ASSERT(layer < kLayerCount);
		// 誤用検出: SetLayer はそのレイヤーの全再構築(画面遷移・ホットリロード・ライブ編集)。
		// **毎フレーム再構築し続けている**なら宣言層を毎フレーム再実行している(このフレームワークに
		// diff は無い)。単発〜数フレームの再構築は正当なので、連続回数で判定する。
		// レイヤーごとに判定するので、別レイヤーの所有者(合成ルートとゲーム)は干渉しない。
		[[maybe_unused]] constexpr uint32_t kMaxConsecutiveRebuilds{ 4 }; // ZEN_ASSERT 専用(Retail では未参照)
		const bool consecutive{ _lastSetLayerFrame[layer] != kNoFrame
			&& _frameNumber <= _lastSetLayerFrame[layer] + 1 };
		_consecutiveSetLayer[layer] = consecutive ? _consecutiveSetLayer[layer] + 1 : 1;
		ZEN_ASSERT_MSG(_consecutiveSetLayer[layer] < kMaxConsecutiveRebuilds,
			u8"SetLayer を毎フレーム呼んでいる(宣言層の再実行はこのフレームワークでは不要)");
		_lastSetLayerFrame[layer] = _frameNumber;

		if (_layers[layer] != nullptr)
		{
			// effect(binding)を先に殺してから unmount → 破棄。
			_layerScopes[layer].Reset();
			_layers[layer]->Unmount();
			_layers[layer].reset();
		}

		_layers[layer] = std::move(content);
		if (_layers[layer] != nullptr)
		{
			_layers[layer]->Mount(*this, _layerScopes[layer]);
			_layers[layer]->InvalidateLayout();
		}
		_viewportDirty = true;	// 新レイヤーは未 arrange(次の UpdateLayout で必ず配置する)
		RequestRepaint();
	}

	UiWidget* UiRoot::GetLayer(const uint32_t layer) const noexcept
	{
		ZEN_ASSERT(layer < kLayerCount);
		return _layers[layer].get();
	}

	UiWidget* UiRoot::GetTopmostLayer() const noexcept
	{
		for (uint32_t layer{ kLayerCount }; layer-- > 0;)
		{
			if (_layers[layer] != nullptr)
			{
				return _layers[layer].get();
			}
		}
		return nullptr;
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
		// レイヤーは互いに独立(各々がビューポート全面に measure/arrange される)。
		for (uint32_t layer{ 0 }; layer < kLayerCount; ++layer)
		{
			UiWidget* const content{ _layers[layer].get() };
			if (content == nullptr || (!_viewportDirty && !content->NeedsLayout()))
			{
				continue;	// 定常フレーム: 何もしない
			}
			content->Measure(UiConstraints::Tight(_viewportSize));
			content->Arrange(UiRect{ Vector2f{}, _viewportSize });
		}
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
		if (GetTopmostLayer() == nullptr || !ConsumeRepaintRequest())
		{
			return false;
		}
		const uint32_t fontVersionBefore{ _fontProvider != nullptr ? _fontProvider->GetGlyphCacheVersion() : 0u };
		drawList.Reset(UiRect{ Vector2f{}, _viewportSize });
		_viewportSlots.Reset(); // 再記録時のみクリア(定常フレームは drawList と同じく前回の内容を再利用)
		UiPaintContext context{ drawList, _fontProvider, &_viewportSlots };
		// 奥のレイヤーから順に記録する(scene viewport → ゲームUI → デバッグ)。
		for (uint32_t layer{ 0 }; layer < kLayerCount; ++layer)
		{
			if (_layers[layer] != nullptr)
			{
				_layers[layer]->Paint(context);
			}
		}
		// 描画中にグリフキャッシュ世代が変わった(後から描いたテキストがアトラスを成長させた)なら、
		// 先に描いたテキストの UV が古い。次フレームで再記録する(グリフ確保済みなので収束する)。
		if (_fontProvider != nullptr && _fontProvider->GetGlyphCacheVersion() != fontVersionBefore)
		{
			RequestRepaint();
		}
		return true;
	}
}
