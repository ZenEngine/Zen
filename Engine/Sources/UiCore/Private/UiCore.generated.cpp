// このファイルはZenHeaderToolによって自動生成されています。手で編集しないでください。
// 再生成: ZenHeaderTool <SourcesRoot>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnUiCore/Commands/UiCommand.h>
#include <ZnUiCore/Geometry/UiGeometry.h>
#include <ZnUiCore/Layout/UiLayoutTypes.h>
#include <ZnUiCore/Style/UiStyles.h>
#include <ZnUiCore/Text/UiFontProvider.h>
#include <ZnUiCore/Widgets/UiButton.h>
#include <ZnUiCore/Widgets/UiCacheLayer.h>
#include <ZnUiCore/Widgets/UiCheckBox.h>
#include <ZnUiCore/Widgets/UiComboBox.h>
#include <ZnUiCore/Widgets/UiContentWidget.h>
#include <ZnUiCore/Widgets/UiDropZone.h>
#include <ZnUiCore/Widgets/UiImage.h>
#include <ZnUiCore/Widgets/UiLayoutPanels.h>
#include <ZnUiCore/Widgets/UiLeafWidget.h>
#include <ZnUiCore/Widgets/UiListView.h>
#include <ZnUiCore/Widgets/UiMenu.h>
#include <ZnUiCore/Widgets/UiOverlay.h>
#include <ZnUiCore/Widgets/UiPanel.h>
#include <ZnUiCore/Widgets/UiPopup.h>
#include <ZnUiCore/Widgets/UiProgressBar.h>
#include <ZnUiCore/Widgets/UiScreen.h>
#include <ZnUiCore/Widgets/UiScrollBar.h>
#include <ZnUiCore/Widgets/UiScrollBox.h>
#include <ZnUiCore/Widgets/UiShow.h>
#include <ZnUiCore/Widgets/UiSlider.h>
#include <ZnUiCore/Widgets/UiSplitter.h>
#include <ZnUiCore/Widgets/UiStackPanel.h>
#include <ZnUiCore/Widgets/UiTabControl.h>
#include <ZnUiCore/Widgets/UiTextBlock.h>
#include <ZnUiCore/Widgets/UiTextBox.h>
#include <ZnUiCore/Widgets/UiTreeView.h>
#include <ZnUiCore/Widgets/UiViewportSlot.h>
#include <ZnUiCore/Widgets/UiWidget.h>

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiCommandScope)
	ZEN_REFLECT_SUPER(UiOverlay)
ZEN_END_REFLECT(UiCommandScope)
}
}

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

ZEN_BEGIN_REFLECT_ENUM_NAMED(::zen::ui::UiDock, UiDock)
	ZEN_REFLECT_ENUM_VALUE(Left)
	ZEN_REFLECT_ENUM_VALUE(Top)
	ZEN_REFLECT_ENUM_VALUE(Right)
	ZEN_REFLECT_ENUM_VALUE(Bottom)
ZEN_END_REFLECT_ENUM(::zen::ui::UiDock)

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
	ZEN_REFLECT_FIELD(gridRow)
	ZEN_REFLECT_FIELD(gridColumn)
	ZEN_REFLECT_FIELD(gridRowSpan)
	ZEN_REFLECT_FIELD(gridColumnSpan)
	ZEN_REFLECT_FIELD(dock)
	ZEN_REFLECT_FIELD(horizontalAlignment)
	ZEN_REFLECT_FIELD(verticalAlignment)
ZEN_END_REFLECT(UiLayoutParams)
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
	ZEN_REFLECT_FIELD(family)
	ZEN_REFLECT_FIELD(size)
	ZEN_REFLECT_FIELD(weight)
	ZEN_REFLECT_FIELD(italic)
ZEN_END_REFLECT(UiFontDesc)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiButton)
	ZEN_REFLECT_SUPER(UiContentWidget)
	ZEN_REFLECT_FIELD(_normalColor)
	ZEN_REFLECT_FIELD_SETTER(_normalColor, SetNormalColor)
	ZEN_REFLECT_FIELD(_hoveredColor)
	ZEN_REFLECT_FIELD_SETTER(_hoveredColor, SetHoveredColor)
	ZEN_REFLECT_FIELD(_pressedColor)
	ZEN_REFLECT_FIELD_SETTER(_pressedColor, SetPressedColor)
	ZEN_REFLECT_FIELD(_disabledColor)
	ZEN_REFLECT_FIELD(_focusBorderColor)
	ZEN_REFLECT_FIELD(_shadow)
	ZEN_REFLECT_FIELD(_cornerRadius)
	ZEN_REFLECT_FIELD_SETTER(_cornerRadius, SetCornerRadius)
	ZEN_REFLECT_FIELD(_hoverScale)
	ZEN_REFLECT_FIELD_SETTER(_hoverScale, SetHoverScale)
	ZEN_REFLECT_FIELD(_pressedScale)
	ZEN_REFLECT_FIELD_SETTER(_pressedScale, SetPressedScale)
ZEN_END_REFLECT(UiButton)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiCacheLayer)
	ZEN_REFLECT_SUPER(UiOverlay)
ZEN_END_REFLECT(UiCacheLayer)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiCheckBox)
	ZEN_REFLECT_SUPER(UiLeafWidget)
	ZEN_REFLECT_FIELD(_checked)
	ZEN_REFLECT_FIELD_SETTER(_checked, SetChecked)
ZEN_END_REFLECT(UiCheckBox)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiComboBox)
	ZEN_REFLECT_SUPER(UiWidget)
ZEN_END_REFLECT(UiComboBox)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiContentWidget)
	ZEN_REFLECT_SUPER(UiWidget)
ZEN_END_REFLECT(UiContentWidget)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiDropZone)
	ZEN_REFLECT_SUPER(UiOverlay)
ZEN_END_REFLECT(UiDropZone)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiImage)
	ZEN_REFLECT_SUPER(UiLeafWidget)
	ZEN_REFLECT_FIELD(_tint)
	ZEN_REFLECT_FIELD_SETTER(_tint, SetTint)
	ZEN_REFLECT_FIELD(_nineSlice)
	ZEN_REFLECT_FIELD_SETTER(_nineSlice, SetNineSlice)
	ZEN_REFLECT_FIELD(_cornerRadius)
	ZEN_REFLECT_FIELD_SETTER(_cornerRadius, SetCornerRadius)
	ZEN_REFLECT_FIELD(_gradientStart)
	ZEN_REFLECT_FIELD(_gradientEnd)
	ZEN_REFLECT_FIELD(_gradientVertical)
	ZEN_REFLECT_FIELD(_hasGradient)
ZEN_END_REFLECT(UiImage)
}
}

ZEN_BEGIN_REFLECT_ENUM_NAMED(::zen::ui::UiGridUnit, UiGridUnit)
	ZEN_REFLECT_ENUM_VALUE(Auto)
	ZEN_REFLECT_ENUM_VALUE(Pixel)
	ZEN_REFLECT_ENUM_VALUE(Star)
ZEN_END_REFLECT_ENUM(::zen::ui::UiGridUnit)

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_STRUCT(UiGridLength)
	ZEN_REFLECT_FIELD(unit)
	ZEN_REFLECT_FIELD(value)
ZEN_END_REFLECT(UiGridLength)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiGrid)
	ZEN_REFLECT_SUPER(UiPanel)
	ZEN_REFLECT_FIELD(_rows)
	ZEN_REFLECT_FIELD_SETTER(_rows, SetRows)
	ZEN_REFLECT_FIELD(_columns)
	ZEN_REFLECT_FIELD_SETTER(_columns, SetColumns)
	ZEN_REFLECT_FIELD(_spacing)
	ZEN_REFLECT_FIELD_SETTER(_spacing, SetSpacing)
ZEN_END_REFLECT(UiGrid)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiDockPanel)
	ZEN_REFLECT_SUPER(UiPanel)
	ZEN_REFLECT_FIELD(_lastChildFill)
	ZEN_REFLECT_FIELD_SETTER(_lastChildFill, SetLastChildFill)
ZEN_END_REFLECT(UiDockPanel)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiWrapPanel)
	ZEN_REFLECT_SUPER(UiPanel)
	ZEN_REFLECT_FIELD(_direction)
	ZEN_REFLECT_FIELD_SETTER(_direction, SetDirection)
	ZEN_REFLECT_FIELD(_spacing)
	ZEN_REFLECT_FIELD_SETTER(_spacing, SetSpacing)
ZEN_END_REFLECT(UiWrapPanel)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiLeafWidget)
	ZEN_REFLECT_SUPER(UiWidget)
ZEN_END_REFLECT(UiLeafWidget)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiListRow)
	ZEN_REFLECT_SUPER(UiOverlay)
ZEN_END_REFLECT(UiListRow)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiListView)
	ZEN_REFLECT_SUPER(UiWidget)
ZEN_END_REFLECT(UiListView)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiMenuItem)
	ZEN_REFLECT_SUPER(UiWidget)
	ZEN_REFLECT_FIELD(_checkable)
	ZEN_REFLECT_FIELD_SETTER(_checkable, SetCheckable)
	ZEN_REFLECT_FIELD(_checked)
	ZEN_REFLECT_FIELD_SETTER(_checked, SetChecked)
ZEN_END_REFLECT(UiMenuItem)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiMenuSeparator)
	ZEN_REFLECT_SUPER(UiWidget)
ZEN_END_REFLECT(UiMenuSeparator)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiMenu)
	ZEN_REFLECT_SUPER(UiStackPanel)
ZEN_END_REFLECT(UiMenu)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiMenuBar)
	ZEN_REFLECT_SUPER(UiStackPanel)
ZEN_END_REFLECT(UiMenuBar)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiMenuBarItem)
	ZEN_REFLECT_SUPER(UiWidget)
ZEN_END_REFLECT(UiMenuBarItem)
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
ZEN_BEGIN_REFLECT_CLASS(UiPopupHost)
	ZEN_REFLECT_SUPER(UiWidget)
ZEN_END_REFLECT(UiPopupHost)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiPopup)
	ZEN_REFLECT_SUPER(UiOverlay)
ZEN_END_REFLECT(UiPopup)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiToolTip)
	ZEN_REFLECT_SUPER(UiWidget)
	ZEN_REFLECT_FIELD(_text)
	ZEN_REFLECT_FIELD_SETTER(_text, SetText)
ZEN_END_REFLECT(UiToolTip)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiProgressBar)
	ZEN_REFLECT_SUPER(UiLeafWidget)
	ZEN_REFLECT_FIELD(_fillColor)
	ZEN_REFLECT_FIELD_SETTER(_fillColor, SetFillColor)
	ZEN_REFLECT_FIELD(_backgroundColor)
	ZEN_REFLECT_FIELD_SETTER(_backgroundColor, SetBackgroundColor)
	ZEN_REFLECT_FIELD(_cornerRadius)
	ZEN_REFLECT_FIELD_SETTER(_cornerRadius, SetCornerRadius)
ZEN_END_REFLECT(UiProgressBar)
}
}

ZEN_BEGIN_REFLECT_ENUM_NAMED(::zen::ui::UiInputMode, UiInputMode)
	ZEN_REFLECT_ENUM_VALUE(Game)
	ZEN_REFLECT_ENUM_VALUE(Menu)
	ZEN_REFLECT_ENUM_VALUE(All)
ZEN_END_REFLECT_ENUM(::zen::ui::UiInputMode)

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiScreen)
	ZEN_REFLECT_SUPER(UiOverlay)
	ZEN_REFLECT_FIELD(_inputMode)
	ZEN_REFLECT_FIELD_SETTER(_inputMode, SetInputMode)
	ZEN_REFLECT_FIELD(_desiredFocus)
	ZEN_REFLECT_FIELD_SETTER(_desiredFocus, SetDesiredFocus)
	ZEN_REFLECT_FIELD(_restoreFocus)
	ZEN_REFLECT_FIELD_SETTER(_restoreFocus, SetRestoreFocus)
	ZEN_REFLECT_FIELD(_takesFocus)
	ZEN_REFLECT_FIELD_SETTER(_takesFocus, SetTakesFocus)
	ZEN_REFLECT_FIELD(_backCommand)
	ZEN_REFLECT_FIELD_SETTER(_backCommand, SetBackCommand)
ZEN_END_REFLECT(UiScreen)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiScrollBar)
	ZEN_REFLECT_SUPER(UiLeafWidget)
	ZEN_REFLECT_FIELD(_orientation)
	ZEN_REFLECT_FIELD_SETTER(_orientation, SetOrientation)
ZEN_END_REFLECT(UiScrollBar)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiScrollBox)
	ZEN_REFLECT_SUPER(UiContentWidget)
	ZEN_REFLECT_FIELD(_wheelStep)
	ZEN_REFLECT_FIELD_SETTER(_wheelStep, SetWheelStep)
ZEN_END_REFLECT(UiScrollBox)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiShow)
	ZEN_REFLECT_SUPER(UiContentWidget)
ZEN_END_REFLECT(UiShow)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiSlider)
	ZEN_REFLECT_SUPER(UiLeafWidget)
	ZEN_REFLECT_FIELD(_value)
	ZEN_REFLECT_FIELD_SETTER(_value, SetValue)
	ZEN_REFLECT_FIELD(_navStep)
	ZEN_REFLECT_FIELD_SETTER(_navStep, SetNavStep)
ZEN_END_REFLECT(UiSlider)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiSplitter)
	ZEN_REFLECT_SUPER(UiPanel)
	ZEN_REFLECT_FIELD(_orientation)
	ZEN_REFLECT_FIELD_SETTER(_orientation, SetOrientation)
	ZEN_REFLECT_FIELD(_firstLength)
	ZEN_REFLECT_FIELD_SETTER(_firstLength, SetFirstLength)
	ZEN_REFLECT_FIELD(_minFirst)
	ZEN_REFLECT_FIELD(_minSecond)
ZEN_END_REFLECT(UiSplitter)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiStackPanel)
	ZEN_REFLECT_SUPER(UiPanel)
	ZEN_REFLECT_FIELD(_direction)
	ZEN_REFLECT_FIELD_SETTER(_direction, SetDirection)
	ZEN_REFLECT_FIELD(_spacing)
	ZEN_REFLECT_FIELD_SETTER(_spacing, SetSpacing)
ZEN_END_REFLECT(UiStackPanel)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiTabHeader)
	ZEN_REFLECT_SUPER(UiWidget)
	ZEN_REFLECT_FIELD(_closable)
	ZEN_REFLECT_FIELD_SETTER(_closable, SetClosable)
ZEN_END_REFLECT(UiTabHeader)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiTabStrip)
	ZEN_REFLECT_SUPER(UiPanel)
ZEN_END_REFLECT(UiTabStrip)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiTabControl)
	ZEN_REFLECT_SUPER(UiWidget)
ZEN_END_REFLECT(UiTabControl)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiTextBlock)
	ZEN_REFLECT_SUPER(UiLeafWidget)
	ZEN_REFLECT_FIELD(_text)
	ZEN_REFLECT_FIELD_SETTER(_text, SetText)
	ZEN_REFLECT_FIELD(_font)
	ZEN_REFLECT_FIELD(_color)
	ZEN_REFLECT_FIELD_SETTER(_color, SetColor)
ZEN_END_REFLECT(UiTextBlock)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiTextBox)
	ZEN_REFLECT_SUPER(UiLeafWidget)
	ZEN_REFLECT_FIELD(_placeholder)
	ZEN_REFLECT_FIELD_SETTER(_placeholder, SetPlaceholder)
	ZEN_REFLECT_FIELD(_multiLine)
	ZEN_REFLECT_FIELD_SETTER(_multiLine, SetMultiLine)
	ZEN_REFLECT_FIELD(_readOnly)
	ZEN_REFLECT_FIELD_SETTER(_readOnly, SetReadOnly)
ZEN_END_REFLECT(UiTextBox)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiTreeExpander)
	ZEN_REFLECT_SUPER(UiWidget)
ZEN_END_REFLECT(UiTreeExpander)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiTreeView)
	ZEN_REFLECT_SUPER(UiListView)
	ZEN_REFLECT_FIELD(_indent)
	ZEN_REFLECT_FIELD_SETTER(_indent, SetIndent)
ZEN_END_REFLECT(UiTreeView)
}
}

namespace zen
{
namespace ui
{
ZEN_BEGIN_REFLECT_CLASS(UiViewportSlot)
	ZEN_REFLECT_SUPER(UiLeafWidget)
ZEN_END_REFLECT(UiViewportSlot)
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
	ZEN_REFLECT_FIELD_SETTER(_semanticRole, SetSemanticRole)
	ZEN_REFLECT_FIELD(_semanticName)
	ZEN_REFLECT_FIELD_SETTER(_semanticName, SetSemanticName)
	ZEN_REFLECT_FIELD(_toolTip)
	ZEN_REFLECT_FIELD_SETTER(_toolTip, SetToolTip)
	ZEN_REFLECT_FIELD(_layoutParams)
	ZEN_REFLECT_FIELD(_preferredSize)
	ZEN_REFLECT_FIELD_SETTER(_preferredSize, SetPreferredSize)
	ZEN_REFLECT_FIELD(_visibility)
	ZEN_REFLECT_FIELD_SETTER(_visibility, SetVisibility)
	ZEN_REFLECT_FIELD(_enabled)
	ZEN_REFLECT_FIELD_SETTER(_enabled, SetEnabled)
	ZEN_REFLECT_FIELD(_focusable)
	ZEN_REFLECT_FIELD_SETTER(_focusable, SetFocusable)
	ZEN_REFLECT_FIELD(_renderPivot)
	ZEN_REFLECT_FIELD_SETTER(_renderPivot, SetRenderPivot)
ZEN_END_REFLECT(UiWidget)
}
}
