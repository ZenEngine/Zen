#include <gtest/gtest.h>
#include <ZnCore/Misc/CommandLine.h>
#include <ZnCore/Modules/ModuleManager.h>
#include <ZnCore/Misc/Unattended.h>

// EXE のモジュール宣言(メモリオーバーライド + 静的リンクアンカー。1 バイナリ 1 回。詳細は ModuleManager.h)。
ZEN_IMPLEMENT_APPLICATION(WorldPartitionTests)

int main(int argc, char** argv) // presubmit-allow(cpp-no-plain-int): C++ 標準が決める main の署名
{
	// テストは常に無人実行: assert/abort/クラッシュで窓を出さず、失敗として終わる(Unattended.h)。
	zen::EnableUnattendedMode();
	::testing::InitGoogleTest(&argc, argv);
	// テスト exe の引数(--name=value)は CommandLine::Get() で読む(gtest の引数は読み飛ばされるだけで害は無い)。
	if (!zen::CommandLine::Get().ParseProcess(argc, argv))
	{
		return 2;
	}
	return RUN_ALL_TESTS();
}
