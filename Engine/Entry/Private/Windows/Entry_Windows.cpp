#if ZEN_PLATFORM_WINDOWS
#include "Launcher.h"
#include <Windows.h>

int WINAPI wWinMain(
	[[maybe_unused]] _In_ HINSTANCE hInstance,
	[[maybe_unused]] _In_opt_ HINSTANCE hPrevInstance,
	[[maybe_unused]] _In_ LPWSTR lpCmdLine,
	[[maybe_unused]] _In_ int nCmdShow)
{
	return zen::MainRun();
}
#endif