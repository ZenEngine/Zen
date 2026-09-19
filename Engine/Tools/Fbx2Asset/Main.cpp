// Zen-Fbx2Asset.exe: Zen-Fbx2AssetHost.dll(FBX → geometry artifact / scene.json)の CLI ラッパ。
// 引数解釈と stdout/stderr へのログ出力だけを担う。変換本体・自己テストは DLL 側(Tools/Fbx2AssetHost)。
#include <Fbx2AssetHost.h>
#include <ZnCore/Modules/ModuleManager.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

// EXE のモジュール宣言(メモリオーバーライド + 静的リンクアンカー。1 バイナリ 1 回。詳細は ModuleManager.h)。
ZEN_IMPLEMENT_APPLICATION(Fbx2Asset)

namespace
{
	// DLL からのログ行。info/warn は stdout、error は stdout+stderr(エディタ経由の起動は stderr を失敗理由に使う)。
	void PrintLogLine(void* /*user*/, const int level, const char* line)
	{
		std::printf("%s\n", line);
		if (level >= 2)
		{
			std::fprintf(stderr, "%s\n", line);
		}
	}
}

int main(int argc, char** argv)
{
	if (argc < 2)
	{
		std::printf("usage: Fbx2Asset <input.fbx> <outputDir> [options]      (メッシュノードごとに geometry artifact + scene.json を出力)\n");
		std::printf("       Fbx2Asset <input.fbx> <output.znasset> [options] (互換: 全ノードを1メッシュへ統合)\n");
		std::printf("       Fbx2Asset --selftest <output.znasset>\n");
		std::printf("       Fbx2Asset --selftest-skin <outputDir>\n");
		std::printf("options:\n");
		std::printf("  --unit-scale=<metersPerFbxUnit>  単位変換の係数を指定(省略時は FBX の SystemUnit から自動決定。\n");
		std::printf("                                   例: cm アセット=0.01、変換なし=1。メタデータが嘘の FBX 向け)\n");
		std::printf("  --up-axis=<y|z>                  軸系の宣言を上書き(メタデータが嘘の FBX 向け)\n");
		return 1;
	}

	// 段階ログは即時フラッシュする(パイプ/リダイレクト下でもどこで止まったか分かるように)。
	std::setvbuf(stdout, nullptr, _IONBF, 0);

	if (argc >= 3 && std::strcmp(argv[1], "--selftest-skin") == 0)
	{
		return ZenRunFbxSkinSelfTest(argv[2], &PrintLogLine, nullptr);
	}
	if (argc >= 3 && std::strcmp(argv[1], "--selftest") == 0)
	{
		return ZenRunFbxSelfTest(argv[2], &PrintLogLine, nullptr);
	}
	if (argc < 3)
	{
		std::printf("[error] output path is required\n");
		return 1;
	}

	ZenFbxImportOptions options{};
	options.size = sizeof(ZenFbxImportOptions);
	for (int argIndex = 3; argIndex < argc; ++argIndex)
	{
		if (std::strncmp(argv[argIndex], "--up-axis=", 10) == 0)
		{
			const char axis{ argv[argIndex][10] };
			if (axis != 'y' && axis != 'Y' && axis != 'z' && axis != 'Z')
			{
				std::printf("[error] invalid --up-axis (expected y or z): %s\n", argv[argIndex] + 10);
				return 4;
			}
			options.upAxisOverride = axis;
		}
		else if (std::strncmp(argv[argIndex], "--unit-scale=", 13) == 0)
		{
			options.metersPerUnitOverride = std::atof(argv[argIndex] + 13);
			if (options.metersPerUnitOverride <= 0.0)
			{
				std::printf("[error] invalid --unit-scale (must be > 0): %s\n", argv[argIndex]);
				return 4;
			}
		}
		else
		{
			std::printf("[warn] unknown option ignored: %s\n", argv[argIndex]);
		}
	}

	return ZenImportFbx(argv[1], argv[2], &options, &PrintLogLine, nullptr);
}
