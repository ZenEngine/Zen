#include <ZnUi/UiApplication.h>
#include "UiRenderer.h"

namespace zen
{
	void UiApplication::Tick()
	{
		DrawWindows();
	}

	void UiApplication::DrawWindows()
	{
		_renderer->DrawWindows();
	}
}