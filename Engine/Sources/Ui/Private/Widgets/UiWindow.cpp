#include <ZnUi/Widgets/UiWindow.h>
#include <ZnUi/UiApplication.h>
#include <ZnUi/UiRenderer.h>
#include <ZnAppCore/Window.h>

namespace zen
{
	void UiWindow::Show()
	{
		// 先にウィンドウを表示してから SwapChain を作成する。
		// ShowWindow でウィンドウが最終モニタへ載り DPI/レイアウトが確定した後の GetClientSize を使うため。
		// 表示前は client サイズが不定(DPI 補正前の過大値になることがあり、ShowWindow は既定サイズのままだと
		// WM_SIZE を出さないので自動補正もされず、過大 SwapChain のまま=高負荷で固定される)。
		if (_platformWindow)
		{
			_platformWindow->Show();
		}
		UiApplication::GetInstance()->GetRenderer()->CreateViewport(*this); // 冪等(再 Show で再生成しない)
		_visible = true;
	}

	void UiWindow::Hide()
	{
		if (_platformWindow)
		{
			_platformWindow->Hide();
		}
		_visible = false; // 描画ループから外れる(swapchain は保持)
	}
}


