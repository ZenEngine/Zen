#include <gtest/gtest.h>

#include <ZnCore/Misc/Paths.h>
#include <ZenTesting/TempDirectory.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <process.h>
#include <string>
#include <string_view>

// HeaderTool(ZenHeaderTool)のエディタ向けの属性(ZNPROPERTY(ColorGradingMode = Gain))を、一時フォルダの架空モジュールで確かめる
// (Docs/Design/ColorGrading.md §6)。生成コードに ZEN_REFLECT_FIELD_EDITOR_META が出ること・不正な値と付けられない型はエラーになること。
namespace
{
	std::filesystem::path HeaderToolPath()
	{
		const zen::Path engine{ zen::Paths::EngineDirectory() };
		const std::filesystem::path engineDir{ std::u8string_view{ engine.GetData(), static_cast<size_t>(engine.Len()) } };
		return engineDir / "Binaries" / "tools" / "win64" / "Zen-HeaderTool.exe";
	}

	/** 架空モジュール Fake を root/Sources に作り、HeaderTool を走らせる。終了コードを返す(起動できなければ -1)。 */
	intptr_t RunHeaderTool(const std::filesystem::path& root, const char* header)
	{
		std::error_code ec{};
		const std::filesystem::path includeDir{ root / "Sources" / "Fake" / "Public" / "Fake" };
		std::filesystem::create_directories(includeDir, ec);
		std::filesystem::create_directories(root / "Sources" / "Fake" / "Private", ec);
		{
			std::ofstream file{ includeDir / "Fake.h", std::ios::binary };
			file << header;
		}
		const std::filesystem::path tool{ HeaderToolPath() };
		if (!std::filesystem::exists(tool, ec))
		{
			return -1;
		}
		// 空白を含むパスは引用符で囲む(_wspawnv は引数を空白で連結するだけ)。
		const std::wstring sources{ L"\"" + (root / "Sources").wstring() + L"\"" };
		const std::wstring quotedTool{ L"\"" + tool.wstring() + L"\"" };
		const wchar_t* argv[]{ quotedTool.c_str(), sources.c_str(), nullptr };
		return _wspawnv(_P_WAIT, tool.c_str(), argv);
	}

	std::string ReadGeneratedCpp(const std::filesystem::path& root)
	{
		std::ifstream file{ root / "Sources" / "Fake" / "Private" / "Fake.generated.cpp", std::ios::binary };
		return std::string{ std::istreambuf_iterator<char>{ file }, std::istreambuf_iterator<char>{} };
	}

	[[nodiscard]] std::string Module(const char* property)
	{
		return std::string{ "#pragma once\nnamespace fake\n{\n\tZNSTRUCT()\n\tstruct Grade final\n\t{\n\t\tZEN_REFLECT_BODY_VALUE()\n\t\t" }
			+ property + "\n\t};\n}\n";
	}
}

TEST(HeaderToolEditorMetaTest, ColorGradingModeIsEmittedAsEditorMeta)
{
	const zen::test::TempDirectory temp{ "ZenHeaderToolEditorMeta" };
	const std::filesystem::path root{ temp / "with space" / "valid" };
	const intptr_t exitCode{ RunHeaderTool(root, Module("ZNPROPERTY(ColorGradingMode = Gain) Vector4f gain{ 1.0f, 1.0f, 1.0f, 1.0f };").c_str()) };
	ASSERT_NE(exitCode, -1) << "HeaderTool が見つからない: " << HeaderToolPath().string();
	ASSERT_EQ(exitCode, 0);
	const std::string generated{ ReadGeneratedCpp(root) };
	EXPECT_NE(generated.find("ZEN_REFLECT_FIELD_EDITOR_META(gain, u8\"ColorGradingMode\", u8\"Gain\")"), std::string::npos) << generated;
}

TEST(HeaderToolEditorMetaTest, UnknownModeAndWrongTypeAreRejected)
{
	const zen::test::TempDirectory temp{ "ZenHeaderToolEditorMeta" };
	const intptr_t unknownMode{ RunHeaderTool(temp / "mode", Module("ZNPROPERTY(ColorGradingMode = Saturation) Vector4f gain{};").c_str()) };
	ASSERT_NE(unknownMode, -1) << "HeaderTool が見つからない: " << HeaderToolPath().string();
	EXPECT_NE(unknownMode, 0) << "許していない値は生成時エラー";
	const intptr_t wrongType{ RunHeaderTool(temp / "type", Module("ZNPROPERTY(ColorGradingMode = Gain) float gain{ 1.0f };").c_str()) };
	EXPECT_NE(wrongType, 0) << "Vector4f 以外に付けたら生成時エラー";
	EXPECT_TRUE(ReadGeneratedCpp(temp / "type").empty());
}

// 明示の番号 Field=N は廃止(#124。フィールドは名前で識別する)。書いたら生成時エラーで止まり、生成物も出ない。
TEST(HeaderToolEditorMetaTest, ExplicitFieldIdIsRejected)
{
	const zen::test::TempDirectory temp{ "ZenHeaderToolEditorMeta" };
	const intptr_t exitCode{ RunHeaderTool(temp / "fieldid", Module("ZNPROPERTY(Field = 1) float gain{ 1.0f };").c_str()) };
	ASSERT_NE(exitCode, -1) << "HeaderTool が見つからない: " << HeaderToolPath().string();
	EXPECT_NE(exitCode, 0) << "Field=N は廃止 = 生成時エラー";
	EXPECT_TRUE(ReadGeneratedCpp(temp / "fieldid").empty());
}
