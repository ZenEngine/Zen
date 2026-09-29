#include "../Launcher.h"
#include <ZnCore/Modules/ModuleManager.h>
#include <ZnCore/Misc/CommandLine.h>
#include <ZnCore/Misc/Unattended.h>

#if ZEN_PLATFORM_LINUX
// EXE のモジュール宣言(メモリオーバーライド + 静的リンクアンカー。1 バイナリ 1 回。詳細は ModuleManager.h)。
ZEN_IMPLEMENT_APPLICATION(Entry)

int main(int argc, char* argv[])
{
	if (!zen::CommandLine::Get().Parse(argc, argv))
	{
		return 1;
	}
	if (zen::CommandLine::Get().HasOption(u8"unattended"))
	{
		zen::EnableUnattendedMode();
	}
	return zen::MainRun();
}
#endif
