#include <gtest/gtest.h>
#include <ZnCore/Misc/CommandLine.h>
#include <ZnCore/Modules/ModuleManager.h>
#include <ZnCore/Misc/Unattended.h>

// EXE のモジュール宣言(メモリオーバーライド + 静的リンクアンカー。1 バイナリ 1 回。詳細は ModuleManager.h)。
ZEN_IMPLEMENT_APPLICATION(ScriptingTests)

int main(int argc, char** argv)
{
	// テストは常に無人実行: assert/abort/クラッシュで窓を出さず、失敗として終わる(Unattended.h)。
	zen::EnableUnattendedMode();
	// C# の成果物はテスト専用の置き場から読む(各テストが ScriptTestHostDesc() で渡す。ScriptTestManagedDirectory.h)。
	::testing::InitGoogleTest(&argc, argv);
	// テスト exe の引数(--name=value)は CommandLine::Get() で読む(gtest の引数は読み飛ばされるだけで害は無い)。
	if (!zen::CommandLine::Get().ParseProcess(argc, argv))
	{
		return 2;
	}
	return RUN_ALL_TESTS();
}
