#include <ZnUiCore/Paint/UiPaintContext.h>
#include <ZnUiCore/UiRoot.h>
#include <ZnUiCore/Widgets/UiDropZone.h>

namespace zen::ui
{
	UiDropZone::UiDropZone()
	{
		SetVisibility(UiVisibility::Visible);
	}

	void UiDropZone::SetLabel(const StringView label)
	{
		_label.Set(label);
		InvalidateLayout();
	}

	void UiDropZone::SetStyle(const UiDropZoneStyle& style)
	{
		_style = style;
		InvalidateLayout();
	}

	bool UiDropZone::OnFileDrag(const UiFileDragEvent& event)
	{
		const bool accept{ !_filter.IsBound() || _filter.Execute(event.paths) };
		switch (event.kind)
		{
		case UiFileDragKind::Enter:
		case UiFileDragKind::Over:
			if (_dragOver != accept)
			{
				_dragOver = accept;
				InvalidatePaint();
			}
			return accept;
		case UiFileDragKind::Leave:
			_dragOver = false;
			InvalidatePaint();
			return false;
		case UiFileDragKind::Drop:
			_dragOver = false;
			InvalidatePaint();
			if (accept)
			{
				_onDrop.ExecuteIfBound(event.paths);
			}
			return accept;
		}
		return false;
	}

	Vector2f UiDropZone::MeasureContent(const UiConstraints& constraints)
	{
		const Vector2f inner{ UiOverlay::MeasureContent(constraints) };
		IUiFontProvider* const provider{ GetRoot() != nullptr ? GetRoot()->GetFontProvider() : nullptr };
		UiFontDesc font{};
		font.size = _style.fontSize;
		const Vector2f text{ _label.Measure(provider, font, kUiUnbounded) };
		return Vector2f{ inner.GetX() > text.GetX() + 32.0f ? inner.GetX() : text.GetX() + 32.0f,
			inner.GetY() > text.GetY() + 32.0f ? inner.GetY() : text.GetY() + 32.0f };
	}

	void UiDropZone::PaintContent(UiPaintContext& context)
	{
		const UiRect& rect{ GetArrangedRect() };
		UiBoxEffects effects{};
		effects.borderThickness = _dragOver ? 2.0f : 1.0f;
		effects.borderColor = context.ApplyOpacity(ToVertexColor((_dragOver ? _style.borderActive : _style.border)));
		context.DrawList().AddRoundedBox(rect, UiCornerRadii{ _style.cornerRadius },
			context.ApplyOpacity(ToVertexColor((_dragOver ? _style.backgroundActive : _style.background))), effects);
		IUiFontProvider* const provider{ context.FontProvider() };
		if (provider == nullptr || _label.text.IsEmpty())
		{
			return;
		}
		UiFontDesc font{};
		font.size = _style.fontSize;
		_label.Ensure(*provider, font, kUiUnbounded);
		const Vector2f size{ _label.shaped.size };
		_label.Paint(context, Vector2f{ rect.Center().GetX() - size.GetX() * 0.5f, rect.Center().GetY() - size.GetY() * 0.5f },
			context.ApplyOpacity(ToVertexColor(_style.text)));
	}
}
