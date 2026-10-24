#include "../Launcher.h"
#include <ZnCore/Strings/String.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Containers/Array.h>
#include <ZnCore/Modules/ModuleManager.h>
#include <ZnCore/Misc/CommandLine.h>
#include <ZnCore/Misc/Unattended.h>
#include <ZnCore/Strings/StringCast.h>
#include <Windows.h>
#include <sal.h>
#include <shellapi.h>

// EXE のモジュール宣言(メモリオーバーライド + 静的リンクアンカー。1 バイナリ 1 回。詳細は ModuleManager.h)。
ZEN_IMPLEMENT_APPLICATION(Entry)

int WINAPI wWinMain(
	[[maybe_unused]] _In_ HINSTANCE hInstance,
	[[maybe_unused]] _In_opt_ HINSTANCE hPrevInstance,
	[[maybe_unused]] _In_ LPWSTR lpCmdLine,
	[[maybe_unused]] _In_ int nCmdShow)
{
	int argumentCount{ 0 };
	wchar_t** const wideArguments{ ::CommandLineToArgvW(::GetCommandLineW(), &argumentCount) };
	if (!wideArguments)
	{
		return 1;
	}

	zen::TArray<zen::String> arguments{};
	for (int index{ 1 }; index < argumentCount; ++index)
	{
		const zen::TStringCast<char8_t> argument{ zen::StrCast<char8_t>(wideArguments[index]) };
		if (!argument.IsValid())
		{
			::LocalFree(wideArguments);
			return 1;
		}
		arguments.Emplace(argument.View());
	}
	::LocalFree(wideArguments);

	zen::TArray<zen::StringView> argumentViews{};
	for (const zen::String& argument : arguments)
	{
		argumentViews.Emplace(argument);
	}
	if (!zen::CommandLine::Get().Parse(
		zen::Span<const zen::StringView>{ argumentViews.GetData(), argumentViews.size() }))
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
