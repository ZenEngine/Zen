#include "UiLayoutPreviewController.h"

#include <ZnUi/UiLayoutHost.h>
#include <ZnUi/UiSystem.h>
#include <ZnUiCore/Dsl/UiBuilders.h>
#include <ZnUiCore/Serialization/UiAuthoringPath.h>
#include <ZnUiCore/UiRoot.h>
#include <ZnUiCore/Widgets/UiScreenStack.h>
#include <ZnUiCore/Widgets/UiWidget.h>
#include <ZnCore/Strings/Format.h>
#include <imgui.h>
#include <algorithm>
#include <cmath>

namespace zen
{
	namespace
	{
		/**
		* マークアップを作り直す最短間隔(フレーム)。UiRoot::SetLayer は「連続フレームの作り直し」を誤用として
		* 検出するので、エディタが詳細パネルのドラッグで細かく送ってきても、ここで間引いて規約の内側に保つ
		* (最後の内容は必ず反映される = 取りこぼしは無い)。
		*/
		constexpr uint32_t kMinFramesBetweenLoads{ 2 };

		/** 配置領域の周りのキャンバス余白(論理 px)。はみ出した部品を描き、掴めるようにする。 */
		constexpr float kCanvasInset{ 48.0f };

		/** 押してからこれ(物理 px)を超えて動いたらドラッグ(未満はクリック = 選択だけ)。 */
		constexpr float kDragThreshold{ 4.0f };

		/**
		* 掴んだ部品を動かすとき実際に動かす部品: 自分か祖先のうち、親が anchorOffset を読む最寄りのもの
		* (ボタンの中の文字を掴んでもボタンが動く)。レイアウトのルート(= 親がマークアップの外)は動かさない。
		*/
		ui::UiWidget* FindMovable(const ui::UiWidget& layoutRoot, ui::UiWidget* picked)
		{
			for (ui::UiWidget* widget{ picked }; widget != nullptr && widget != &layoutRoot; widget = widget->GetParent())
			{
				const ui::UiWidget* const parent{ widget->GetParent() };
				if (parent != nullptr && ui::HasAnySlotField(parent->GetChildSlotFields(), ui::UiSlotFields::AnchorOffset))
				{
					return widget;
				}
			}
			return nullptr;
		}
	}

	UiLayoutPreviewController::UiLayoutPreviewController() = default;

	UiLayoutPreviewController::~UiLayoutPreviewController()
	{
		Hide();
	}

	void UiLayoutPreviewController::Show(const std::shared_ptr<UiWindow>& window)
	{
		if (_surface != nullptr)
		{
			return;
		}
		UiSystem* const uiSystem{ UiSystem::GetInstance() };
		if (uiSystem == nullptr || window == nullptr)
		{
			return;
		}
		_surface = uiSystem->AttachSurface(window);
		if (_surface == nullptr)
		{
			return;
		}
		// 最初の SetLayer より前にフレームを 1 つ進める(フレーム 0 の SetLayer は誤用検出に掛かる)。
		_surface->root->BeginFrame();
		_surface->root->SetLayoutInset(ui::UiMargin{ kCanvasInset });
		// 背景はシーンレイヤーの単色(3D の viewport は描かない = レイアウト編集に 3D パイプラインを回さない)。
		// レイヤーは配置領域に並ぶ。余白(キャンバス)は負の margin で配置領域の外まで広げた一段暗い単色で塗る
		// (描画のクリップは窓全面なので広げた分も描かれる)。
		// ゲームUIレイヤー(マークアップ)とは別のレイヤーなので、クリックの選択対象にもならない。
		_surface->root->SetLayer(ui::UiRoot::kSceneLayer,
			ui::Overlay().Anchors(ui::UiAnchorPreset::Fill).Children(
				ui::Image().Anchors(ui::UiAnchorPreset::Fill).Margin(ui::UiMargin{ -kCanvasInset })
					.Tint(LinearColor::FromSrgb(0.045f, 0.05f, 0.055f, 1.0f)),
				ui::Image().Anchors(ui::UiAnchorPreset::Fill).Tint(LinearColor::FromSrgb(0.08f, 0.09f, 0.10f, 1.0f))).Build());
		// ゲームUIレイヤーは画面スタック(本体と同じ経路)。マークアップは Game レイヤーの画面として積む。
		ui::UiScreenStack& screens{ _surface->root->InstallScreenStack(std::make_unique<ui::UiScreenStack>()) };
		_host = std::make_unique<UiLayoutHost>(screens, StringView{ ui::UiScreenStack::kGameLayerName });
		_hasApplied = false; // 付け直した面へは同じマークアップでも載せ直す
		_framesSinceApply = kMinFramesBetweenLoads;
	}

	void UiLayoutPreviewController::Hide()
	{
		if (_surface == nullptr)
		{
			return;
		}
		_host.reset();
		if (UiSystem* const uiSystem{ UiSystem::GetInstance() })
		{
			uiSystem->DetachSurface(*_surface);
		}
		_surface = nullptr;
		_hasApplied = false;
		_events.clear();
		_drag = Drag{};
	}

	void UiLayoutPreviewController::SetState(const StringView markup, const StringView selectedPath)
	{
		_pendingMarkup = String{ markup };
		_hasSelection = ui::UiAuthoringPath::Parse(selectedPath, _selectedPath);
	}

	void UiLayoutPreviewController::Update()
	{
		if (_surface == nullptr || _host == nullptr)
		{
			return;
		}
		++_framesSinceApply;
		if (_pendingMarkup.IsEmpty() || (_hasApplied && _pendingMarkup == _appliedMarkup)
			|| _framesSinceApply < kMinFramesBetweenLoads)
		{
			return;
		}
		_appliedMarkup = _pendingMarkup;
		_hasApplied = true;
		_framesSinceApply = 0;
		if (_host->LoadMarkup(_appliedMarkup.ToView()))
		{
			_events.push_back(UiLayoutPreviewEvent{ UiLayoutPreviewEvent::Kind::Loaded, String{} });
		}
		else
		{
			// 読めなければ前の表示のまま(UiLayoutHost の契約)。理由をエディタへ返す。
			_events.push_back(UiLayoutPreviewEvent{ UiLayoutPreviewEvent::Kind::LoadFailed, String{ _host->GetLastError() } });
		}
	}

	float UiLayoutPreviewController::Scale() const noexcept
	{
		return _surface != nullptr && _surface->contentScale > 0.0f ? _surface->contentScale : 1.0f;
	}

	void UiLayoutPreviewController::Select(const Span<const uint32_t> path)
	{
		// 往復を待たずに枠を出す(エディタは Picked を受けて同じ選択を送り返してくる)。
		_selectedPath.Reset();
		for (const uint32_t index : path)
		{
			_selectedPath.Add(index);
		}
		_hasSelection = true;
		_events.push_back(UiLayoutPreviewEvent{ UiLayoutPreviewEvent::Kind::Picked, ui::UiAuthoringPath::ToString(path) });
	}

	void UiLayoutPreviewController::PointerDown(const float physicalX, const float physicalY)
	{
		_drag = Drag{};
		// パスの起点 = マークアップのルート(包まれていれば包まれた側。エディタのツリーと同じ起点)。
		ui::UiWidget* const layer{ _surface != nullptr && _host != nullptr ? _host->GetContentRoot() : nullptr };
		if (layer == nullptr)
		{
			return;
		}
		const float scale{ Scale() };
		ui::UiWidget* const picked{ ui::UiAuthoringPath::PickAt(*layer, Vector2f{ physicalX / scale, physicalY / scale }) };
		TArray<uint32_t> path{};
		if (picked == nullptr || !ui::UiAuthoringPath::PathOf(*layer, *picked, path))
		{
			return; // レイアウトの外(= 何も選ばない)
		}
		Select(Span<const uint32_t>{ path.GetData(), path.Num() });

		ui::UiWidget* const movable{ FindMovable(*layer, picked) };
		if (movable == nullptr || !ui::UiAuthoringPath::PathOf(*layer, *movable, _drag.path))
		{
			return; // 親が位置を持たせない(StackPanel の子など)= 選択だけ
		}
		_drag.startOffset = movable->GetLayoutParams().anchorOffset;
		_drag.startPointer = Vector2f{ physicalX, physicalY };
		_drag.active = true;
	}

	void UiLayoutPreviewController::PointerMove(const float physicalX, const float physicalY)
	{
		if (!_drag.active)
		{
			return;
		}
		const Vector2f delta{ Vector2f{ physicalX, physicalY } - _drag.startPointer };
		if (!_drag.moving)
		{
			if (std::abs(delta.GetX()) + std::abs(delta.GetY()) < kDragThreshold)
			{
				return;
			}
			_drag.moving = true;
			// 掴んだのが中身(ボタンの文字など)でも、動かすのは外側の部品 = 選択もそちらへ移す。
			if (!_hasSelection || _selectedPath.Num() != _drag.path.Num()
				|| !std::equal(_drag.path.begin(), _drag.path.end(), _selectedPath.begin()))
			{
				Select(Span<const uint32_t>{ _drag.path.GetData(), _drag.path.Num() });
			}
		}
		ui::UiWidget* const layer{ _host != nullptr ? _host->GetContentRoot() : nullptr };
		ui::UiWidget* const widget{ layer != nullptr
			? ui::UiAuthoringPath::Resolve(*layer, Span<const uint32_t>{ _drag.path.GetData(), _drag.path.Num() })
			: nullptr };
		if (widget == nullptr)
		{
			_drag = Drag{}; // 作り直しで消えた
			return;
		}
		// 論理 px の整数へ丸める(マークアップに端数を残さない)。
		const float scale{ Scale() };
		widget->SetAnchorOffset(Vector2f{
			std::round(_drag.startOffset.GetX() + delta.GetX() / scale),
			std::round(_drag.startOffset.GetY() + delta.GetY() / scale) });
	}

	void UiLayoutPreviewController::PointerUp()
	{
		const Drag drag{ std::move(_drag) };
		_drag = Drag{};
		if (!drag.active || !drag.moving)
		{
			return;
		}
		ui::UiWidget* const layer{ _host != nullptr ? _host->GetContentRoot() : nullptr };
		const ui::UiWidget* const widget{ layer != nullptr
			? ui::UiAuthoringPath::Resolve(*layer, Span<const uint32_t>{ drag.path.GetData(), drag.path.Num() })
			: nullptr };
		if (widget == nullptr)
		{
			return;
		}
		const Vector2f offset{ widget->GetLayoutParams().anchorOffset };
		const String path{ ui::UiAuthoringPath::ToString(Span<const uint32_t>{ drag.path.GetData(), drag.path.Num() }) };
		_events.push_back(UiLayoutPreviewEvent{ UiLayoutPreviewEvent::Kind::Moved,
			Format(u8"{}|{}|{}", path, static_cast<int32_t>(offset.GetX()), static_cast<int32_t>(offset.GetY())) });
	}

	bool UiLayoutPreviewController::ConsumeEvent(UiLayoutPreviewEvent& outEvent)
	{
		if (_events.empty())
		{
			return false;
		}
		outEvent = std::move(_events.front());
		_events.erase(_events.begin());
		return true;
	}

	namespace
	{
		/**
		* デザイン時のアウトライン(UMG と同じ): 全ノードの矩形を薄く描く。中身が空・大きさ 0 のノードも
		* どこにあるか分かるよう、0 サイズは小さな十字で示す。データの子だけを辿る(内部部品は描かない)。
		*/
		void DrawOutlines(ImDrawList& drawList, const ui::UiWidget& widget, const float scale)
		{
			const ui::UiVisibility visibility{ widget.GetVisibility() };
			if (visibility == ui::UiVisibility::Collapsed || visibility == ui::UiVisibility::Hidden)
			{
				return;
			}
			const ui::UiRect& rect{ widget.GetArrangedRect() };
			const ImVec2 min{ rect.Left() * scale, rect.Top() * scale };
			const ImVec2 max{ (rect.Left() + rect.Width()) * scale, (rect.Top() + rect.Height()) * scale };
			constexpr ImU32 kOutline{ IM_COL32(255, 255, 255, 48) };
			if (rect.Width() * scale < 1.0f || rect.Height() * scale < 1.0f)
			{
				constexpr float kMark{ 5.0f };
				drawList.AddLine(ImVec2{ min.x - kMark, min.y }, ImVec2{ min.x + kMark, min.y }, IM_COL32(255, 200, 64, 200));
				drawList.AddLine(ImVec2{ min.x, min.y - kMark }, ImVec2{ min.x, min.y + kMark }, IM_COL32(255, 200, 64, 200));
			}
			else
			{
				drawList.AddRect(min, max, kOutline);
			}
			for (ui::UiWidget* const child : widget.GetDataChildren())
			{
				DrawOutlines(drawList, *child, scale);
			}
		}
	}

	void UiLayoutPreviewController::DrawSelectionOverlay() const
	{
		ui::UiWidget* const layer{ _host != nullptr ? _host->GetContentRoot() : nullptr };
		if (_surface == nullptr || layer == nullptr)
		{
			return;
		}
		const float outlineScale{ Scale() };
		// 配置領域の縁と大きさ(論理 px)。外側はキャンバスの余白。
		{
			const ui::UiRect area{ _surface->root->GetLayoutRect() };
			const ImVec2 min{ area.Left() * outlineScale, area.Top() * outlineScale };
			const ImVec2 max{ (area.Left() + area.Width()) * outlineScale, (area.Top() + area.Height()) * outlineScale };
			ImDrawList* const background{ ImGui::GetBackgroundDrawList() };
			background->AddRect(ImVec2{ min.x - 1.0f, min.y - 1.0f }, ImVec2{ max.x + 1.0f, max.y + 1.0f }, IM_COL32(255, 255, 255, 96));
			const String size{ Format(u8"{} x {}", static_cast<int32_t>(area.Width()), static_cast<int32_t>(area.Height())) };
			background->AddText(ImVec2{ min.x, min.y - ImGui::GetFontSize() - 4.0f }, IM_COL32(255, 255, 255, 128),
				reinterpret_cast<const char*>(size.c_str()));
		}
		DrawOutlines(*ImGui::GetBackgroundDrawList(), *layer, outlineScale);
		if (!_hasSelection)
		{
			return;
		}
		const ui::UiWidget* const selected{ layer != nullptr
			? ui::UiAuthoringPath::Resolve(*layer, Span<const uint32_t>{ _selectedPath.GetData(), _selectedPath.Num() })
			: nullptr };
		if (selected == nullptr)
		{
			return;
		}
		// レイアウト矩形(論理 px)→ 窓の物理 px。枠は 1px 外側へ出して中身を隠さない。
		const float scale{ Scale() };
		const ui::UiRect& rect{ selected->GetArrangedRect() };
		const ImVec2 min{ rect.Left() * scale - 1.0f, rect.Top() * scale - 1.0f };
		const ImVec2 max{ (rect.Left() + rect.Width()) * scale + 1.0f, (rect.Top() + rect.Height()) * scale + 1.0f };
		ImDrawList* const drawList{ ImGui::GetForegroundDrawList() };
		drawList->AddRect(min, max, IM_COL32(64, 160, 255, 255), 0.0f, 0, 2.0f);
	}
}
