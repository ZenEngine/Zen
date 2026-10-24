// terraincook: エディタの TerrainAsset(.znasset)を読み、runtime 用 cooked .znasset(TerrainProduct)を書き出す CLI。
// 本体は Zen-TerrainCookHost.dll(ZenCookTerrain)= エディタが P/Invoke するのと同じ関数の薄いラッパ
// (TextureCooker と同型。cook の実装を 2 つ持たない)。
#include <TerrainCookHost.h>
#include <ZnCore/Modules/ModuleManager.h>

#define CXXOPTS_NO_EXCEPTIONS
#define CXXOPTS_NO_RTTI
#ifdef _MSC_VER
#pragma warning(push, 0)
#endif
#include <cxxopts/cxxopts.hpp>
#ifdef _MSC_VER
#pragma warning(pop)
#endif

#include <cstdio>
#include <string>

// EXE のモジュール宣言(メモリオーバーライド + 静的リンクアンカー。1 バイナリ 1 回。詳細は ModuleManager.h)。
ZEN_IMPLEMENT_APPLICATION(TerrainCooker)

int main(int argc, char** argv)
{
	cxxopts::Options options{ "terraincook", "Zen terrain cooker (TerrainAsset .znasset -> cooked TerrainProduct .znasset)." };
	options.custom_help("[options]");
	options.add_options()
		("in", "Input terrain .znasset (editor source).", cxxopts::value<std::string>(), "path")
		("out", "Output cooked .znasset.", cxxopts::value<std::string>(), "path")
		("fields", "Field plan (C# TerrainFieldPlan side input; Docs/Design/TerrainFields.md). Omit = no fields.", cxxopts::value<std::string>(), "path")
		("h,help", "Show this help.");

	const cxxopts::ParseResult result{ options.parse(argc, argv) };
	if (result.count("help") > 0 || result.count("in") == 0 || result.count("out") == 0)
	{
		std::printf("%s\n", options.help().c_str());
		return result.count("help") > 0 ? 0 : 1;
	}
	const std::string inPath{ result["in"].as<std::string>() };
	const std::string outPath{ result["out"].as<std::string>() };
	const std::string fieldsPath{ result.count("fields") > 0 ? result["fields"].as<std::string>() : std::string{} };
	// log = null → DLL が stdout(info)/stderr(warn/error)へ出す(旧 exe と同じ出力先)。
	return ZenCookTerrain(inPath.c_str(), fieldsPath.c_str(), outPath.c_str(), nullptr, nullptr);
}
