#include <ZnUiCore/Widgets/UiWidget.h>
#include <ZnCore/Delegate/Delegate.h>
#include <ZnUiCore/Style/UiStyles.h>
#include <ZnCore/Math/Vector2.h>
#include <ZnUiCore/Layout/UiLayoutTypes.h>
#include <ZnUiCore/Geometry/UiGeometry.h>
#include <ZnUiCore/Paint/UiColor.h>
#include <ZnUiCore/Input/UiGestures.h>
#include <ZnUiCore/Paint/UiPaintContext.h>
#include <ZnUiCore/Widgets/UiCheckBox.h>

#include <memory>
#include <utility>

namespace zen::ui
{
	UiCheckBox::UiCheckBox()
	{
		SetVisibility(UiVisibility::Visible);
		SetFocusable(true);
		SetSemanticRole(UiSemanticRole::CheckBox);

		std::unique_ptr<UiClickGesture> click{ std::make_unique<UiClickGesture>() };
		click->onClick = TDelegate<void()>::CreateLambda([this] { Toggle(); });
		AddGesture(std::move(click));
	}

	void UiCheckBox::SetChecked(const bool checked)
	{
		if (_checked == checked)
		{
			return;
		}
		_checked = checked;
		InvalidatePaint();
	}

	void UiCheckBox::Toggle()
	{
		_checked = !_checked;
		InvalidatePaint();
		_onChanged.ExecuteIfBound(_checked);
	}

	void UiCheckBox::SetStyle(const UiCheckBoxStyle& style)
	{
		_style = style;
		InvalidateLayout();	// boxSize が変わり得る
	}

	void UiCheckBox::OnPointerEnter()
	{
		_hovered = true;
		InvalidatePaint();
	}

	void UiCheckBox::OnPointerLeave()
	{
		_hovered = false;
		InvalidatePaint();
	}

	void UiCheckBox::OnFocusChanged(const bool focused)
	{
		_focused = focused;
		InvalidatePaint();
	}

	void UiCheckBox::OnNavAccept()
	{
		Toggle();
	}

	Vector2f UiCheckBox::MeasureContent(const UiConstraints& /*constraints*/)
	{
		return Vector2f{ _style.boxSize, _style.boxSize };
	}

	void UiCheckBox::PaintContent(UiPaintContext& context)
	{
		const UiRect& rect{ GetArrangedRect() };
		const bool enabled{ IsEnabledInHierarchy() };
		const UiColor& boxColor{ !enabled ? _style.disabled : (_hovered ? _style.boxHovered : _style.box) };
		context.DrawList().AddRoundedRect(rect, _style.cornerRadius, context.ApplyOpacity(boxColor.ToRgba8()));
		if (_checked)
		{
			const UiColor& checkColor{ enabled ? _style.check : _style.disabled };
			const float inset{ rect.Width() * 0.25f };
			context.DrawList().AddRoundedRect(
				rect.Deflate(UiMargin{ inset }), _style.cornerRadius * 0.5f,
				context.ApplyOpacity(checkColor.ToRgba8()));
		}
		if (_focused)
		{
			context.DrawList().AddBorder(rect, 2.0f, context.ApplyOpacity(UiColor{ 1.0f, 1.0f, 1.0f, 0.8f }.ToRgba8()));
		}
	}
}
