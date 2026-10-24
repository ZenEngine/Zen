#include <gtest/gtest.h>

#include <ZnCore/Misc/Paths.h>
#include <ZenTesting/TempDirectory.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <process.h>
#include <string>
#include <string_view>

// HeaderTool(ZenHeaderTool)の product の規則を、一時フォルダの架空モジュールに対して実際に走らせて確かめる
// (Docs/Design/ProductVerifyOnce.md §2.1)。実在の product に無い形(直埋めした型の中の参照・ProductSpan<ProductStringRef>・
// 直埋めで 1 段 tail を迂回する宣言・直埋めした型だけの変更)を扱う。
namespace
{
	std::filesystem::path HeaderToolPath()
	{
		const zen::Path engine{ zen::Paths::EngineDirectory() };
		const std::filesystem::path engineDir{ std::u8string_view{ engine.GetData(), static_cast<size_t>(engine.Len()) } };
		return engineDir / "Binaries" / "tools" / "win64" / "Zen-HeaderTool.exe";
	}

	/** 架空モジュール Fake を temp/<case>/Sources に作り、HeaderTool を走らせる。終了コードを返す(起動できなければ -1)。 */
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
		// _wspawnv は引数をそのまま空白で連結するので、空白を含むパス(一時フォルダ)は引用符で囲む。
		// 末尾の \ は閉じ引用符をエスケープしてしまうので、ディレクトリ名は \ で終わらせない(path の連結は終わらない)。
		const std::wstring sources{ L"\"" + (root / "Sources").wstring() + L"\"" };
		const std::wstring quotedTool{ L"\"" + tool.wstring() + L"\"" };
		const wchar_t* argv[]{ quotedTool.c_str(), sources.c_str(), nullptr };
		return _wspawnv(_P_WAIT, tool.c_str(), argv);
	}

	std::string ReadGenerated(const std::filesystem::path& root)
	{
		std::ifstream file{ root / "Sources" / "Fake" / "Public" / "Fake" / "Fake.products.generated.h", std::ios::binary };
		return std::string{ std::istreambuf_iterator<char>{ file }, std::istreambuf_iterator<char>{} };
	}

	/** 生成ヘッダの中の、ある型の特殊化の本文(次の特殊化の手前まで)。 */
	std::string TraitsOf(const std::string& generated, std::string_view type)
	{
		const std::string open{ "template<> struct ProductTraits<::fake::" + std::string{ type } + "> final" };
		const size_t begin{ generated.find(open) };
		if (begin == std::string::npos)
		{
			return {};
		}
		const size_t end{ generated.find("template<> struct ProductTraits<", begin + open.size()) };
		return generated.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
	}

	std::string VersionOf(const std::string& generated, std::string_view type)
	{
		const std::string traits{ TraitsOf(generated, type) };
		const size_t at{ traits.find("kVersion{ 0x") };
		return at == std::string::npos ? std::string{} : traits.substr(at, 22);
	}

	// Inner は文字列を持つ(= 参照を持つ)。Element は Inner を直埋めし、Root は Inner を直埋め・文字列の配列・Element の配列を持つ。
	// 名前順(Element < Inner < Root)と依存順(Inner が先)が違う。
	constexpr const char* kValidModule = R"(#pragma once
namespace fake
{
	ZNSTRUCT(Product)
	struct Inner final
	{
		ZNPROPERTY(Field = 1)
		uint32_t a{ 0 };
		ZNPROPERTY(Field = 2)
		uint32_t b{ 0 };
		ZNPROPERTY(Field = 3)
		ProductStringRef label{};
	};

	ZNSTRUCT(Product)
	struct Element final
	{
		ZNPROPERTY(Field = 1)
		Inner inner{};
	};

	ZNSTRUCT(Product)
	struct Root final
	{
		ZNPROPERTY(Field = 1)
		Inner embedded{};
		ZNPROPERTY(Field = 2)
		ProductSpan<ProductStringRef> names{};
		ZNPROPERTY(Field = 3)
		ProductSpan<Element> elements{};
	};
}
)";

	TEST(ProductLayoutToolTest, VerifyReferencesCoversEmbeddedAndStringArraysInDependencyOrder)
	{
		const zen::test::TempDirectory temp{ "ZenProductLayoutTool" };
		const std::filesystem::path root{ temp / "with space" / "valid" };
		ASSERT_EQ(RunHeaderTool(root, kValidModule), 0) << "HeaderTool: " << HeaderToolPath().string();
		const std::string generated{ ReadGenerated(root) };

		const std::string inner{ TraitsOf(generated, "Inner") };
		const std::string element{ TraitsOf(generated, "Element") };
		const std::string rootTraits{ TraitsOf(generated, "Root") };
		ASSERT_FALSE(inner.empty());
		ASSERT_FALSE(element.empty());
		ASSERT_FALSE(rootTraits.empty());

		EXPECT_NE(inner.find("verifier.CheckString(value.label)"), std::string::npos) << inner;
		EXPECT_NE(element.find("ProductTraits<::fake::Inner>::VerifyReferences(verifier, value.inner)"), std::string::npos) << element;
		EXPECT_NE(rootTraits.find("ProductTraits<::fake::Inner>::VerifyReferences(verifier, value.embedded)"), std::string::npos) << rootTraits;
		EXPECT_NE(rootTraits.find("verifier.CheckStrings(value.names)"), std::string::npos) << rootTraits;
		EXPECT_NE(rootTraits.find("verifier.CheckSpan(value.elements)"), std::string::npos) << rootTraits;
		EXPECT_NE(rootTraits.find("ProductTraits<::fake::Element>::VerifyReferences(verifier, item)"), std::string::npos) << rootTraits;

		// 他の特殊化を呼ぶ前に、その特殊化が宣言されていること。
		EXPECT_LT(generated.find("ProductTraits<::fake::Inner> final"), generated.find("ProductTraits<::fake::Element> final"));
		EXPECT_LT(generated.find("ProductTraits<::fake::Element> final"), generated.find("ProductTraits<::fake::Root> final"));
	}

	TEST(ProductLayoutToolTest, ChangingOnlyAnEmbeddedTypeChangesTheParentVersion)
	{
		// Inner の同じ大きさのフィールド a / b を入れ替える = Root・Element の大きさも offset も変わらない。
		// それでも親の版が変わること(旧 blob を新しい意味で読まない)。
		const zen::test::TempDirectory temp{ "ZenProductLayoutTool" };
		const std::filesystem::path base{ temp.Path() };
		ASSERT_EQ(RunHeaderTool(base / "before", kValidModule), 0);
		std::string swapped{ kValidModule };
		const size_t a{ swapped.find("uint32_t a{ 0 };") };
		const size_t b{ swapped.find("uint32_t b{ 0 };") };
		ASSERT_NE(a, std::string::npos);
		ASSERT_NE(b, std::string::npos);
		swapped.replace(b, 16, "uint32_t a{ 0 };");
		swapped.replace(a, 16, "uint32_t b{ 0 };");
		ASSERT_EQ(RunHeaderTool(base / "after", swapped.c_str()), 0);

		const std::string before{ ReadGenerated(base / "before") };
		const std::string after{ ReadGenerated(base / "after") };
		for (const char* type : { "Inner", "Element", "Root" })
		{
			const std::string versionBefore{ VersionOf(before, type) };
			const std::string versionAfter{ VersionOf(after, type) };
			ASSERT_FALSE(versionBefore.empty()) << type;
			ASSERT_FALSE(versionAfter.empty()) << type;
			EXPECT_NE(versionBefore, versionAfter) << type;
		}
	}

	TEST(ProductLayoutToolTest, SpanInsideAnEmbeddedTypeOfASpanElementIsRejected)
	{
		// span 要素(Element)の直下には span が無いが、直埋めした Inner の中にある = 1 段 tail の迂回。生成時エラーにする。
		constexpr const char* kNestedSpan = R"(#pragma once
namespace fake
{
	ZNSTRUCT(Product)
	struct Inner final
	{
		ZNPROPERTY(Field = 1)
		ProductSpan<uint32_t> values{};
	};

	ZNSTRUCT(Product)
	struct Element final
	{
		ZNPROPERTY(Field = 1)
		Inner inner{};
	};

	ZNSTRUCT(Product)
	struct Root final
	{
		ZNPROPERTY(Field = 1)
		ProductSpan<Element> elements{};
	};
}
)";
		const zen::test::TempDirectory temp{ "ZenProductLayoutTool" };
		const std::filesystem::path root{ temp / "with space" / "nested" };
		const intptr_t exitCode{ RunHeaderTool(root, kNestedSpan) };
		ASSERT_NE(exitCode, -1) << "HeaderTool が見つからない: " << HeaderToolPath().string();
		EXPECT_NE(exitCode, 0);
		EXPECT_TRUE(ReadGenerated(root).empty());
	}
}
