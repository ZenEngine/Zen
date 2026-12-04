#include <gtest/gtest.h>
#include <cstdint>

#include <ZnCore/Misc/CommandLine.h>
#include <ZnCore/Modules/ModuleManager.h>
#include <ZnCore/Misc/Unattended.h>
#include <ZnRhi/PipelineLibraryStore.h>

// EXE のモジュール宣言(メモリオーバーライド + 静的リンクアンカー。1 バイナリ 1 回。詳細は ModuleManager.h)。
ZEN_IMPLEMENT_APPLICATION(RenderIntegrationTests)

int main(int argc, char** argv)
{
	// テストは常に無人実行: assert/abort/クラッシュで窓を出さず、失敗として終わる(Unattended.h)。
	zen::EnableUnattendedMode();
	::testing::InitGoogleTest(&argc, argv);
	// テスト exe の引数(--name=value)は CommandLine::Get() で読む(gtest の引数は読み飛ばされるだけで害は無い)。
	if (!zen::CommandLine::Get().ParseProcess(argc, argv))
	{
		return 2;
	}
	// PSO バイナリをテスト間で使い回す(Docs/Design/PipelineLibrary.md)。テストはデバイスを作り直すたびに同じ PSO を
	// ドライバでコンパイルし直していたので、前のデバイスが書き戻した store を次のデバイスに渡す(ディスクには書かない)。
	zen::rhi::PipelineLibraryStore pipelineLibraryStore{};
	zen::rhi::SetDefaultPipelineLibraryStore(&pipelineLibraryStore);
	const int32_t result{ RUN_ALL_TESTS() };
	zen::rhi::SetDefaultPipelineLibraryStore(nullptr); // store より先に解除
	return result;
}
