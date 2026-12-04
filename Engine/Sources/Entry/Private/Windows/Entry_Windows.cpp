#include "../Launcher.h"
#include <ZnCore/Modules/ModuleManager.h>
#include <ZnCore/Misc/CommandLine.h>
#include <ZnCore/Misc/Unattended.h>
#include <Windows.h>
#include <sal.h>

// EXE のモジュール宣言(メモリオーバーライド + 静的リンクアンカー。1 バイナリ 1 回。詳細は ModuleManager.h)。
ZEN_IMPLEMENT_APPLICATION(Entry)

int WINAPI wWinMain(
	[[maybe_unused]] _In_ HINSTANCE hInstance,
	[[maybe_unused]] _In_opt_ HINSTANCE hPrevInstance,
	[[maybe_unused]] _In_ LPWSTR lpCmdLine,
	[[maybe_unused]] _In_ int nCmdShow)
{
	// 起動引数は OS から UTF-16 で取り直して解析する(CommandLine::ParseProcess)。
	if (!zen::CommandLine::Get().ParseProcess(0, nullptr))
	{
		return 1;
	}
	// テスト・CI・自動開発ループ用。モーダル窓を出さず失敗として終わる(Unattended.h)。
	if (zen::CommandLine::Get().HasOption(u8"unattended"))
	{
		zen::EnableUnattendedMode();
	}

	// 高DPIディスプレイでDWMによるビットマップ拡大(ぼやけ)を避けるため、
	// 最初のウィンドウ生成より前にPer-Monitor-V2 DPI対応を宣言する。
	::SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

	return zen::MainRun();
}
