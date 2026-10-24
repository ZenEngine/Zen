#include <ZnCore/AssertionMacros.h>
#include <ZnUiCore/Paint/UiPaintContext.h>
#include <ZnUiCore/Text/UiFontProvider.h>
#include <ZnUiCore/UiRoot.h>
#include <ZnUiCore/Widgets/UiScreenStack.h>
#include <ZnUiCore/Widgets/UiShow.h>
#include <ZnUiCore/Widgets/UiWidget.h>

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
		ZEN_ASSERT_MSG(!(layer == kGameLayer && _screens != nullptr),
			u8"kGameLayer は画面スタックが所有している(画面は GetScreens()->Push で出す)");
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

	UiScreenStack& UiRoot::InstallScreenStack(std::unique_ptr<UiScreenStack> stack)
	{
		ZEN_ASSERT(stack != nullptr && _screens == nullptr);
		UiScreenStack& installed{ *stack };
		SetLayer(kGameLayer, std::move(stack));
		_screens = &installed;
		return installed;
	}

	UiWidget* UiRoot::GetLayer(const uint32_t layer) const noexcept
	{
		ZEN_ASSERT(layer < kLayerCount);
		return _layers[layer].get();
	}

	bool UiRoot::HasAnyLayer() const noexcept
	{
		for (uint32_t layer{ 0 }; layer < kLayerCount; ++layer)
		{
			if (_layers[layer] != nullptr)
			{
				return true;
			}
		}
		return false;
	}

	UiWidget* UiRoot::GetTopmostLayer() const noexcept
	{
		for (uint32_t layer{ kPopupLayer }; layer-- > 0;)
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

	void UiRoot::SetLayoutInset(const UiMargin& inset)
	{
		if (_layoutInset == inset)
		{
			return;
		}
		_layoutInset = inset;
		_viewportDirty = true;
		RequestRepaint();
	}

	UiPopupHost* UiRoot::GetPopupHost() const noexcept
	{
		return static_cast<UiPopupHost*>(_layers[kPopupLayer].get());
	}

	UiPopupHost& UiRoot::EnsurePopupHost()
	{
		if (_layers[kPopupLayer] == nullptr)
		{
			SetLayer(kPopupLayer, std::make_unique<UiPopupHost>());
		}
		return *GetPopupHost();
	}

	UiPopupId UiRoot::OpenPopup(std::unique_ptr<UiWidget> content, const UiPopupOptions& options)
	{
		const UiPopupId id{ EnsurePopupHost().Open(std::move(content), options) };
		RequestRepaint();
		return id;
	}

	void UiRoot::ClosePopup(const UiPopupId id)
	{
		if (UiPopupHost* const host{ GetPopupHost() })
		{
			host->Close(id);
			if (id == _toolTipPopup)
			{
				_toolTipPopup = kUiPopupNone;
			}
			RequestRepaint();
		}
	}

	void UiRoot::ClosePopupGroup(const uint32_t group)
	{
		if (UiPopupHost* const host{ GetPopupHost() })
		{
			host->CloseGroup(group);
			if (group == kUiPopupGroupToolTip)
			{
				_toolTipPopup = kUiPopupNone;
			}
			RequestRepaint();
		}
	}

	void UiRoot::CloseAllPopups()
	{
		if (UiPopupHost* const host{ GetPopupHost() })
		{
			host->CloseAll();
			_toolTipPopup = kUiPopupNone;
			RequestRepaint();
		}
	}

	bool UiRoot::IsPopupOpen(const UiPopupId id) const noexcept
	{
		const UiPopupHost* const host{ GetPopupHost() };
		return host != nullptr && host->IsOpen(id);
	}

	UiWidget* UiRoot::GetPopupContent(const UiPopupId id) const noexcept
	{
		const UiPopupHost* const host{ GetPopupHost() };
		return host != nullptr ? host->GetContent(id) : nullptr;
	}

	UiPopupId UiRoot::FindPopupOf(const UiWidget& widget) const noexcept
	{
		const UiPopupHost* const host{ GetPopupHost() };
		return host != nullptr ? host->FindPopupOf(widget) : kUiPopupNone;
	}

	std::size_t UiRoot::GetOpenPopupCount() const noexcept
	{
		const UiPopupHost* const host{ GetPopupHost() };
		return host != nullptr ? host->GetOpenCount() : 0;
	}

	void UiRoot::UpdateToolTip(const float deltaSeconds)
	{
		// ホバー元: hover 中のウィジェットから上へ、ツールチップ文字列を持つ最寄りのもの。
		UiWidget* source{ nullptr };
		for (UiWidget* widget{ _inputDispatcher.GetHovered() }; widget != nullptr; widget = widget->GetParent())
		{
			if (!widget->GetToolTip().IsEmpty())
			{
				source = widget;
				break;
			}
		}
		const uint32_t serial{ _inputDispatcher.GetPointerDownSerial() };
		const bool pressed{ serial != _toolTipPointerSerial };
		if (source != UiWidget::Resolve(_toolTipSource) || pressed)
		{
			// 元が変わった / 押下された: 表示中なら閉じ、タイマーを戻す。
			if (_toolTipPopup != kUiPopupNone)
			{
				ClosePopup(_toolTipPopup);
			}
			_toolTipSource = source != nullptr ? source->GetHandle() : UiWidgetHandle{};
			_toolTipHoverSeconds = 0.0f;
			_toolTipPointerSerial = serial;
		}
		if (source == nullptr || _toolTipPopup != kUiPopupNone)
		{
			return;
		}
		_toolTipHoverSeconds += deltaSeconds;
		if (_toolTipHoverSeconds < _toolTipDelay)
		{
			return;
		}
		std::unique_ptr<UiToolTip> tip{ std::make_unique<UiToolTip>() };
		tip->SetText(source->GetToolTip());
		tip->SetStyle(_toolTipStyle);
		UiPopupOptions options{};
		options.anchor = UiRect{ _inputDispatcher.GetLastPointerPosition(), Vector2f{} };
		options.placement = UiPopupPlacement::AtPoint;
		options.offset = Vector2f{ 12.0f, 20.0f };	// カーソルの下
		options.group = kUiPopupGroupToolTip;
		options.modal = false;
		options.lightDismiss = false;
		options.hitTestable = false;
		_toolTipPopup = OpenPopup(std::move(tip), options);
	}

	void UiRoot::UpdateLayout()
	{
		// 閉じたポップアップの unmount/破棄(配送の外=ここで行うのが安全)。
		if (UiPopupHost* const host{ GetPopupHost() })
		{
			host->FlushClosed();
		}
		// レイヤーは互いに独立(各々がビューポート全面 = LayoutInset で縮めた矩形に measure/arrange される)。
		const UiRect layoutRect{ GetLayoutRect() };
		for (uint32_t layer{ 0 }; layer < kLayerCount; ++layer)
		{
			UiWidget* const content{ _layers[layer].get() };
			if (content == nullptr || (!_viewportDirty && !content->NeedsLayout()))
			{
				continue;	// 定常フレーム: 何もしない
			}
			content->Measure(UiConstraints::Tight(layoutRect.size));
			content->Arrange(layoutRect);
		}
		_viewportDirty = false;
	}

	void UiRoot::TickAnimations(const float deltaSeconds)
	{
		_animationClock.Tick(deltaSeconds);
		if (UiWidget* const focused{ _inputDispatcher.GetFocusManager().GetFocused() })
		{
			focused->OnFocusedTick(deltaSeconds);
		}
		UpdateToolTip(deltaSeconds);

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
		if (!HasAnyLayer() || !ConsumeRepaintRequest())
		{
			return false;
		}
		const uint32_t fontVersionBefore{ _fontProvider != nullptr ? _fontProvider->GetGlyphCacheVersion() : 0u };
		drawList.Reset(UiRect{ Vector2f{}, _viewportSize });
		_viewportSlots.Reset(); // 再記録時のみクリア(定常フレームは drawList と同じく前回の内容を再利用)
		_lastPaintStats = UiPaintStats{};
		UiPaintContext context{ drawList, _fontProvider, &_viewportSlots };
		context.SetStats(&_lastPaintStats);
		context.SetFontVersion(fontVersionBefore);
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
