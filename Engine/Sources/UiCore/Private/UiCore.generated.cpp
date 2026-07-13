// このファイルはZenHeaderToolによって自動生成されています。手で編集しないでください。
// 再生成: ZenHeaderTool <SourcesRoot>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnUiCore/Geometry/UiGeometry.h>
#include <ZnUiCore/Layout/UiLayoutTypes.h>
#include <ZnUiCore/Paint/UiColor.h>
#include <ZnUiCore/Style/UiStyles.h>
#include <ZnUiCore/Text/UiFontProvider.h>
#include <ZnUiCore/Widgets/UiButton.h>
#include <ZnUiCore/Widgets/UiCheckBox.h>
#include <ZnUiCore/Widgets/UiImage.h>
#include <ZnUiCore/Widgets/UiOverlay.h>
#include <ZnUiCore/Widgets/UiPanel.h>
#include <ZnUiCore/Widgets/UiProgressBar.h>
#include <ZnUiCore/Widgets/UiScrollBox.h>
#include <ZnUiCore/Widgets/UiShow.h>
#include <ZnUiCore/Widgets/UiSlider.h>
#include <ZnUiCore/Widgets/UiStackPanel.h>
#include <ZnUiCore/Widgets/UiTextBlock.h>
#include <ZnUiCore/Widgets/UiWidget.h>

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_STRUCT(UiMargin)
	ZEN_REFLECT_FIELD(left)
	ZEN_REFLECT_FIELD(top)
	ZEN_REFLECT_FIELD(right)
	ZEN_REFLECT_FIELD(bottom)
ZEN_END_REFLECT(UiMargin)
}
}

ZEN_BEGIN_REFLECT_ENUM_NAMED(::zen::ui::UiAlignment, UiAlignment)
	ZEN_REFLECT_ENUM_VALUE(Start)
	ZEN_REFLECT_ENUM_VALUE(Center)
	ZEN_REFLECT_ENUM_VALUE(End)
	ZEN_REFLECT_ENUM_VALUE(Stretch)
ZEN_END_REFLECT_ENUM(::zen::ui::UiAlignment)

ZEN_BEGIN_REFLECT_ENUM_NAMED(::zen::ui::UiAnchorPreset, UiAnchorPreset)
	ZEN_REFLECT_ENUM_VALUE(TopLeft)
	ZEN_REFLECT_ENUM_VALUE(TopCenter)
	ZEN_REFLECT_ENUM_VALUE(TopRight)
	ZEN_REFLECT_ENUM_VALUE(CenterLeft)
	ZEN_REFLECT_ENUM_VALUE(Center)
	ZEN_REFLECT_ENUM_VALUE(CenterRight)
	ZEN_REFLECT_ENUM_VALUE(BottomLeft)
	ZEN_REFLECT_ENUM_VALUE(BottomCenter)
	ZEN_REFLECT_ENUM_VALUE(BottomRight)
	ZEN_REFLECT_ENUM_VALUE(Fill)
ZEN_END_REFLECT_ENUM(::zen::ui::UiAnchorPreset)

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_STRUCT(UiAnchors)
	ZEN_REFLECT_FIELD(min)
	ZEN_REFLECT_FIELD(max)
ZEN_END_REFLECT(UiAnchors)
}
}

ZEN_BEGIN_REFLECT_ENUM_NAMED(::zen::ui::UiStackDirection, UiStackDirection)
	ZEN_REFLECT_ENUM_VALUE(Vertical)
	ZEN_REFLECT_ENUM_VALUE(Horizontal)
ZEN_END_REFLECT_ENUM(::zen::ui::UiStackDirection)

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_STRUCT(UiLayoutParams)
	ZEN_REFLECT_FIELD(margin)
	ZEN_REFLECT_FIELD(anchors)
	ZEN_REFLECT_FIELD(anchorOffset)
	ZEN_REFLECT_FIELD(crossAlignment)
	ZEN_REFLECT_FIELD(flexGrow)
ZEN_END_REFLECT(UiLayoutParams)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_STRUCT(UiColor)
	ZEN_REFLECT_FIELD(r)
	ZEN_REFLECT_FIELD(g)
	ZEN_REFLECT_FIELD(b)
	ZEN_REFLECT_FIELD(a)
ZEN_END_REFLECT(UiColor)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_STRUCT(UiShadowStyle)
	ZEN_REFLECT_FIELD(size)
	ZEN_REFLECT_FIELD(offset)
	ZEN_REFLECT_FIELD(color)
ZEN_END_REFLECT(UiShadowStyle)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_STRUCT(UiFontDesc)
	ZEN_REFLECT_FIELD(size)
ZEN_END_REFLECT(UiFontDesc)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiButton)
	ZEN_REFLECT_SUPER(UiOverlay)
	ZEN_REFLECT_FIELD(_normalColor)
	ZEN_REFLECT_FIELD(_hoveredColor)
	ZEN_REFLECT_FIELD(_pressedColor)
	ZEN_REFLECT_FIELD(_disabledColor)
	ZEN_REFLECT_FIELD(_focusBorderColor)
	ZEN_REFLECT_FIELD(_shadow)
	ZEN_REFLECT_FIELD(_cornerRadius)
	ZEN_REFLECT_FIELD(_hoverScale)
	ZEN_REFLECT_FIELD(_pressedScale)
ZEN_END_REFLECT(UiButton)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiCheckBox)
	ZEN_REFLECT_SUPER(UiWidget)
	ZEN_REFLECT_FIELD(_checked)
ZEN_END_REFLECT(UiCheckBox)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiImage)
	ZEN_REFLECT_SUPER(UiWidget)
	ZEN_REFLECT_FIELD(_tint)
	ZEN_REFLECT_FIELD(_nineSlice)
	ZEN_REFLECT_FIELD(_cornerRadius)
	ZEN_REFLECT_FIELD(_gradientStart)
	ZEN_REFLECT_FIELD(_gradientEnd)
	ZEN_REFLECT_FIELD(_gradientVertical)
	ZEN_REFLECT_FIELD(_hasGradient)
ZEN_END_REFLECT(UiImage)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiOverlay)
	ZEN_REFLECT_SUPER(UiPanel)
ZEN_END_REFLECT(UiOverlay)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiPanel)
	ZEN_REFLECT_SUPER(UiWidget)
ZEN_END_REFLECT(UiPanel)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiProgressBar)
	ZEN_REFLECT_SUPER(UiWidget)
	ZEN_REFLECT_FIELD(_fillColor)
	ZEN_REFLECT_FIELD(_backgroundColor)
	ZEN_REFLECT_FIELD(_cornerRadius)
ZEN_END_REFLECT(UiProgressBar)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiScrollBox)
	ZEN_REFLECT_SUPER(UiWidget)
	ZEN_REFLECT_FIELD(_wheelStep)
ZEN_END_REFLECT(UiScrollBox)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiShow)
	ZEN_REFLECT_SUPER(UiWidget)
ZEN_END_REFLECT(UiShow)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiSlider)
	ZEN_REFLECT_SUPER(UiWidget)
	ZEN_REFLECT_FIELD(_value)
	ZEN_REFLECT_FIELD(_navStep)
ZEN_END_REFLECT(UiSlider)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiStackPanel)
	ZEN_REFLECT_SUPER(UiPanel)
	ZEN_REFLECT_FIELD(_direction)
	ZEN_REFLECT_FIELD(_spacing)
ZEN_END_REFLECT(UiStackPanel)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiTextBlock)
	ZEN_REFLECT_SUPER(UiWidget)
	ZEN_REFLECT_FIELD(_text)
	ZEN_REFLECT_FIELD(_font)
	ZEN_REFLECT_FIELD(_color)
ZEN_END_REFLECT(UiTextBlock)
}
}

ZEN_BEGIN_REFLECT_ENUM_NAMED(::zen::ui::UiVisibility, UiVisibility)
	ZEN_REFLECT_ENUM_VALUE(Visible)
	ZEN_REFLECT_ENUM_VALUE(SelfHitTestInvisible)
	ZEN_REFLECT_ENUM_VALUE(HitTestInvisible)
	ZEN_REFLECT_ENUM_VALUE(Hidden)
	ZEN_REFLECT_ENUM_VALUE(Collapsed)
ZEN_END_REFLECT_ENUM(::zen::ui::UiVisibility)

ZEN_BEGIN_REFLECT_ENUM_NAMED(::zen::ui::UiSemanticRole, UiSemanticRole)
	ZEN_REFLECT_ENUM_VALUE(None)
	ZEN_REFLECT_ENUM_VALUE(Panel)
	ZEN_REFLECT_ENUM_VALUE(Text)
	ZEN_REFLECT_ENUM_VALUE(Image)
	ZEN_REFLECT_ENUM_VALUE(Button)
	ZEN_REFLECT_ENUM_VALUE(CheckBox)
	ZEN_REFLECT_ENUM_VALUE(Slider)
	ZEN_REFLECT_ENUM_VALUE(ProgressBar)
	ZEN_REFLECT_ENUM_VALUE(ScrollArea)
ZEN_END_REFLECT_ENUM(::zen::ui::UiSemanticRole)

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiWidget)
	ZEN_REFLECT_FIELD(_semanticRole)
	ZEN_REFLECT_FIELD(_semanticName)
	ZEN_REFLECT_FIELD(_layoutParams)
	ZEN_REFLECT_FIELD(_preferredSize)
	ZEN_REFLECT_FIELD(_visibility)
	ZEN_REFLECT_FIELD(_enabled)
	ZEN_REFLECT_FIELD(_focusable)
	ZEN_REFLECT_FIELD(_renderPivot)
ZEN_END_REFLECT(UiWidget)
}
}
