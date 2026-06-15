#pragma once
#include <ZnUi/UiApi.h>
#include "UiWidget.h"

namespace zen
{
	class ZNUI_API UiSingleChildWidget : public UiWidget
	{
	public:
		virtual ~UiSingleChildWidget() = default;
	};
}