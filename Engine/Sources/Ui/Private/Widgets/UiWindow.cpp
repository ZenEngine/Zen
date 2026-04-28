#include <ZnUi/Widgets/UiWindow.h>
#include <ZnUi/UiApplication.h>
#include "./../UiRenderer.h"

namespace zen
{
	void UiWindow::Show()
	{
		// 表示されたらSwapChainを作成する。
		UiApplication::GetInstance()->GetRenderer()->CreateViewport(*this);
	}
}


