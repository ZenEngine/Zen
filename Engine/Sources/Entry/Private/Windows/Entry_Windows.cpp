#include "../Launcher.h"
#include <Windows.h>

int WINAPI wWinMain(
	[[maybe_unused]] _In_ HINSTANCE hInstance,
	[[maybe_unused]] _In_opt_ HINSTANCE hPrevInstance,
	[[maybe_unused]] _In_ LPWSTR lpCmdLine,
	[[maybe_unused]] _In_ int nCmdShow)
{
	// 高DPIディスプレイでDWMによるビットマップ拡大(ぼやけ)を避けるため、
	// 最初のウィンドウ生成より前にPer-Monitor-V2 DPI対応を宣言する。
	::SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

	return zen::MainRun();
}