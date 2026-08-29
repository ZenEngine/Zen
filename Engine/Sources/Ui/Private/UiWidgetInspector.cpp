#include "UiWidgetInspector.h"

#include <ZnUi/UiSystem.h>
#include <ZnUiCore/Input/UiInputDispatcher.h>
#include <ZnUiCore/UiRoot.h>

#include <imgui.h>

#include <cstdio>
#include <cstring>

namespace zen
{
	namespace
	{
		[[nodiscard]] const char* VisibilityName(const ui::UiVisibility visibility) noexcept
		{
			switch (visibility)
			{
			case ui::UiVisibility::Visible: return "Visible";
			case ui::UiVisibility::SelfHitTestInvisible: return "SelfHitInv";
			case ui::UiVisibility::HitTestInvisible: return "HitInv";
			case ui::UiVisibility::Hidden: return "Hidden";
			case ui::UiVisibility::Collapsed: return "Collapsed";
			}
			return "?";
		}

		[[nodiscard]] const char* TypeName(const ui::UiWidget& widget) noexcept
		{
			return reinterpret_cast<const char*>(widget.GetTypeInfo().GetName());
		}

		/** 型名が filter を含むか(空なら常に真)。 */
		[[nodiscard]] bool MatchesFilter(const ui::UiWidget& widget, const char* const filter) noexcept
		{
			if (filter[0] == '\0')
			{
				return true;
			}
			if (std::strstr(TypeName(widget), filter) != nullptr)
			{
				return true;
			}
			const StringView name{ widget.GetSemanticName() };
			return !name.IsEmpty() && std::strstr(reinterpret_cast<const char*>(String{ name }.c_str()), filter) != nullptr;
		}

		[[nodiscard]] bool SubtreeMatches(const ui::UiWidget& widget, const char* const filter)
		{
			if (MatchesFilter(widget, filter))
			{
				return true;
			}
			for (const std::unique_ptr<ui::UiWidget>& child : widget.GetChildren())
			{
				if (SubtreeMatches(*child, filter))
				{
					return true;
				}
			}
			return false;
		}

		/** UI 論理px の矩形を画面(物理px)へ描く。 */
		void DrawHighlight(const ui::UiRect& rect, const float scale, const ImU32 color)
		{
			const ImVec2 min{ rect.Left() * scale, rect.Top() * scale };
			const ImVec2 max{ rect.Right() * scale, rect.Bottom() * scale };
			ImDrawList* const draw{ ImGui::GetForegroundDrawList() };
			draw->AddRectFilled(min, max, (color & 0x00FFFFFFu) | 0x30000000u);
			draw->AddRect(min, max, color, 0.0f, 0, 2.0f);
		}
	}

	void UiWidgetInspector::Draw(UiSystem& uiSystem, bool* const open)
	{
		ImGui::SetNextWindowSize(ImVec2(520.0f, 640.0f), ImGuiCond_FirstUseEver);
		if (!ImGui::Begin("UI Inspector (Lite)", open))
		{
			ImGui::End();
			return;
		}
		ImGui::Checkbox("Highlight", &_highlight);
		ImGui::SameLine();
		ImGui::Checkbox("Show collapsed", &_showCollapsed);
		ImGui::SameLine();
		ImGui::SetNextItemWidth(160.0f);
		ImGui::InputTextWithHint("##filter", "type / semantic name", _filter, sizeof(_filter));

		_hovered = ui::UiWidgetHandle{};
		DrawRoot("Main window", uiSystem.GetRoot(), uiSystem.GetContentScale());
		// 追加窓(サーフェス)はメイン窓のオーバーレイには矩形を描けないので一覧のみ。
		std::size_t surfaceIndex{ 0 };
		for (const std::unique_ptr<UiWindowSurface>& surface : uiSystem.GetSurfaces())
		{
			char label[64]{};
			std::snprintf(label, sizeof(label), "Window surface %zu%s", surfaceIndex++, surface->open ? "" : " (closed/pooled)");
			if (surface->open && surface->root != nullptr)
			{
				DrawRoot(label, *surface->root, 0.0f);
			}
			else
			{
				ImGui::TextDisabled("%s", label);
			}
		}
		ImGui::End();

		// ハイライト(メイン窓のみ。scale=0 の root は描かない)。
		if (_highlight)
		{
			const float scale{ uiSystem.GetContentScale() };
			if (ui::UiWidget* const hovered{ ui::UiWidget::Resolve(_hovered) }; hovered != nullptr && hovered->GetRoot() == &uiSystem.GetRoot())
			{
				DrawHighlight(hovered->GetArrangedRect(), scale, IM_COL32(255, 200, 60, 255));
			}
			if (ui::UiWidget* const selected{ ui::UiWidget::Resolve(_selected) }; selected != nullptr && selected->GetRoot() == &uiSystem.GetRoot())
			{
				DrawHighlight(selected->GetArrangedRect(), scale, IM_COL32(90, 200, 255, 255));
			}
		}
	}

	void UiWidgetInspector::DrawRoot(const char* const label, ui::UiRoot& root, const float contentScale)
	{
		if (!ImGui::CollapsingHeader(label, ImGuiTreeNodeFlags_DefaultOpen))
		{
			return;
		}
		ImGui::PushID(&root);
		ui::UiInputDispatcher& dispatcher{ root.GetInputDispatcher() };
		const ui::UiPaintStats& paint{ root.GetLastPaintStats() };
		const Vector2f viewport{ root.GetViewportSize() };
		ImGui::Text("viewport %.0f x %.0f (logical)  frame %llu", viewport.GetX(), viewport.GetY(),
			static_cast<unsigned long long>(root.GetFrameNumber()));
		ImGui::Text("paint: cache layers recorded %u / replayed %u", paint.recordedCacheLayers, paint.replayedCacheLayers);
		const ui::UiWidget* const focused{ dispatcher.GetFocusManager().GetFocused() };
		const ui::UiWidget* const topModal{ dispatcher.GetTopModal() };
		const ui::UiWidget* const capture{ dispatcher.GetPointerCapture() };
		const ui::UiWidget* const hovered{ dispatcher.GetHovered() };
		ImGui::Text("focus: %s   hover: %s", focused != nullptr ? TypeName(*focused) : "-", hovered != nullptr ? TypeName(*hovered) : "-");
		ImGui::Text("capture: %s   top modal: %s   popups: %zu   tooltip: %s",
			capture != nullptr ? TypeName(*capture) : "-", topModal != nullptr ? TypeName(*topModal) : "-",
			root.GetOpenPopupCount(), root.IsToolTipShown() ? "shown" : "-");

		static const char* const kLayerNames[]{ "Scene", "Game", "Debug", "Popup" };
		for (uint32_t layer{ 0 }; layer < ui::UiRoot::kLayerCount; ++layer)
		{
			ui::UiWidget* const content{ root.GetLayer(layer) };
			if (content == nullptr)
			{
				ImGui::TextDisabled("[%s] (empty)", kLayerNames[layer]);
				continue;
			}
			if (ImGui::TreeNodeEx(kLayerNames[layer], ImGuiTreeNodeFlags_DefaultOpen, "[%s]", kLayerNames[layer]))
			{
				DrawTree(*content, root, 0);
				ImGui::TreePop();
			}
		}
		if (ui::UiWidget* const selected{ ui::UiWidget::Resolve(_selected) }; selected != nullptr && selected->GetRoot() == &root)
		{
			ImGui::Separator();
			DrawSelectedDetails(root, contentScale);
		}
		ImGui::PopID();
	}

	void UiWidgetInspector::DrawTree(ui::UiWidget& widget, ui::UiRoot& root, const int depth)
	{
		if (!_showCollapsed && widget.GetVisibility() == ui::UiVisibility::Collapsed)
		{
			return;
		}
		if (!SubtreeMatches(widget, _filter))
		{
			return;
		}
		const Span<const std::unique_ptr<ui::UiWidget>> children{ widget.GetChildren() };
		ImGuiTreeNodeFlags flags{ ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth };
		if (children.empty())
		{
			flags |= ImGuiTreeNodeFlags_Leaf;
		}
		if (_selected == widget.GetHandle())
		{
			flags |= ImGuiTreeNodeFlags_Selected;
		}
		if (depth < 2)
		{
			flags |= ImGuiTreeNodeFlags_DefaultOpen;
		}
		const ui::UiRect& rect{ widget.GetArrangedRect() };
		const StringView semantic{ widget.GetSemanticName() };
		const bool dirty{ widget.NeedsLayout() };
		const bool cacheDirty{ widget.IsPaintCacheBoundary() && widget.IsPaintCacheDirty() };
		char label[256]{};
		std::snprintf(label, sizeof(label), "%s%s%s  [%s]%s%s  %.0f,%.0f %.0fx%.0f  #%llx",
			TypeName(widget),
			semantic.IsEmpty() ? "" : " \"", semantic.IsEmpty() ? "" : reinterpret_cast<const char*>(String{ semantic }.c_str()),
			VisibilityName(widget.GetVisibility()),
			widget.IsEnabled() ? "" : " disabled",
			dirty ? " *layout" : (cacheDirty ? " *cache" : ""),
			rect.Left(), rect.Top(), rect.Width(), rect.Height(),
			static_cast<unsigned long long>(widget.GetHandle().raw));
		if (!widget.IsMounted())
		{
			ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(255, 90, 90, 255));
		}
		const bool opened{ ImGui::TreeNodeEx(&widget, flags, "%s", label) };
		if (!widget.IsMounted())
		{
			ImGui::PopStyleColor();
		}
		if (ImGui::IsItemHovered())
		{
			_hovered = widget.GetHandle();
		}
		if (ImGui::IsItemClicked())
		{
			_selected = widget.GetHandle();
		}
		if (opened)
		{
			for (const std::unique_ptr<ui::UiWidget>& child : children)
			{
				DrawTree(*child, root, depth + 1);
			}
			ImGui::TreePop();
		}
	}

	void UiWidgetInspector::DrawSelectedDetails(ui::UiRoot& root, const float contentScale)
	{
		ui::UiWidget* const widget{ ui::UiWidget::Resolve(_selected) };
		if (widget == nullptr)
		{
			return;
		}
		ImGui::Text("Selected: %s  #%llx", TypeName(*widget), static_cast<unsigned long long>(widget->GetHandle().raw));
		ImGui::Text("mounted: %s   parent: %s", widget->IsMounted() ? "yes" : "NO",
			widget->GetParent() != nullptr ? TypeName(*widget->GetParent()) : "-");
		const ui::UiRect& rect{ widget->GetArrangedRect() };
		const Vector2f desired{ widget->GetDesiredSize() };
		ImGui::Text("rect: %.1f, %.1f  %.1f x %.1f (logical)   physical %.0f x %.0f",
			rect.Left(), rect.Top(), rect.Width(), rect.Height(), rect.Width() * contentScale, rect.Height() * contentScale);
		ImGui::Text("desired: %.1f x %.1f   preferred: %.1f x %.1f", desired.GetX(), desired.GetY(),
			widget->GetPreferredSize().GetX(), widget->GetPreferredSize().GetY());
		const ui::UiLayoutParams& params{ widget->GetLayoutParams() };
		ImGui::Text("margin: %.0f %.0f %.0f %.0f   grow: %.1f   grid: r%u c%u (%ux%u)   dock: %d",
			params.margin.left, params.margin.top, params.margin.right, params.margin.bottom, params.flexGrow,
			params.gridRow, params.gridColumn, params.gridRowSpan, params.gridColumnSpan, static_cast<int>(params.dock));
		ImGui::Text("visibility: %s   enabled: %s (hierarchy %s)   focusable: %s   wantsWheel: %s",
			VisibilityName(widget->GetVisibility()), widget->IsEnabled() ? "yes" : "no", widget->IsEnabledInHierarchy() ? "yes" : "no",
			widget->IsFocusable() ? "yes" : "no", widget->WantsWheelInput() ? "yes" : "no");
		ImGui::Text("layout dirty: %s   paint cache boundary: %s%s   clips children: %s   render transform: %s",
			widget->NeedsLayout() ? "yes" : "no", widget->IsPaintCacheBoundary() ? "yes" : "no",
			widget->IsPaintCacheBoundary() ? (widget->IsPaintCacheDirty() ? " (dirty)" : " (clean)") : "",
			widget->ClipsChildren() ? "yes" : "no", widget->HasRenderTransform() ? "yes" : "no");
		ImGui::Text("text input: %s   keyboard: %s   tooltip: %s   cursor: %d",
			widget->WantsTextInput() ? "yes" : "no", widget->WantsKeyboard() ? "yes" : "no",
			widget->GetToolTip().IsEmpty() ? "-" : reinterpret_cast<const char*>(String{ widget->GetToolTip() }.c_str()),
			static_cast<int>(widget->GetCursorShape()));
		const ui::UiPopupId popup{ root.FindPopupOf(*widget) };
		if (popup != ui::kUiPopupNone)
		{
			ImGui::Text("in popup #%u", popup);
		}
		if (ImGui::Button("Focus"))
		{
			root.GetInputDispatcher().GetFocusManager().SetFocus(widget);
		}
		ImGui::SameLine();
		if (ImGui::Button("Invalidate layout"))
		{
			widget->InvalidateLayout();
		}
		ImGui::SameLine();
		if (ImGui::Button("Invalidate paint"))
		{
			widget->InvalidatePaint();
		}
	}
}
