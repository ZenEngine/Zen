#include <ZnUi/Widgets/UiWindow.h>
#include <ZnUi/UiApplication.h>
#include <ZnUi/UiRenderer.h>
#include <ZnAppCore/Window.h>

namespace zen
{
	void UiWindow::Show()
	{
		// 表示されたらSwapChainを作成する。
		UiApplication::GetInstance()->GetRenderer()->CreateViewport(*this);
		if (_platformWindow)
		{
			_platformWindow->Show();
		}
	}
}


