#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include <gtest/gtest.h>

// 静的検査(§6.2/§10「決定経路に浮動小数を入れない」): 決定経路のソースに float/double トークンが無いことを固定する。
// 対象 = PlacementCook の Public/Private(product の I/O 境界 PlacementProduct.* だけ除外)。コメントと文字列は無視。
namespace
{
	[[nodiscard]] std::string StripCommentsAndStrings(const std::string& src)
	{
		std::string out{};
		out.reserve(src.size());
		for (size_t i = 0; i < src.size();)
		{
			if (src.compare(i, 2, "//") == 0)
			{
				while (i < src.size() && src[i] != '\n') ++i;
				continue;
			}
			if (src.compare(i, 2, "/*") == 0)
			{
				const size_t end{ src.find("*/", i + 2) };
				i = end == std::string::npos ? src.size() : end + 2;
				out.push_back(' ');
				continue;
			}
			if (src[i] == '"')
			{
				++i;
				while (i < src.size() && src[i] != '"')
				{
					if (src[i] == '\\') ++i;
					++i;
				}
				++i;
				out.push_back(' ');
				continue;
			}
			out.push_back(src[i]);
			++i;
		}
		return out;
	}

	[[nodiscard]] bool ContainsIdentifier(const std::string& text, const std::string& ident)
	{
		size_t pos{ 0 };
		while ((pos = text.find(ident, pos)) != std::string::npos)
		{
			const bool leftOk{ pos == 0 || !(std::isalnum(static_cast<unsigned char>(text[pos - 1])) || text[pos - 1] == '_') };
			const size_t end{ pos + ident.size() };
			const bool rightOk{ end >= text.size() || !(std::isalnum(static_cast<unsigned char>(text[end])) || text[end] == '_') };
			if (leftOk && rightOk)
			{
				return true;
			}
			pos = end;
		}
		return false;
	}
}

TEST(PlacementLint, NoFloatingPointInDeterministicSources)
{
	// このファイル(…/PlacementCookTests/Private/PlacementLintTest.cpp)から兄弟モジュールへ。
	const std::filesystem::path root{ std::filesystem::path{ __FILE__ }.parent_path().parent_path().parent_path() / "PlacementCook" };
	ASSERT_TRUE(std::filesystem::exists(root)) << root.string();
	std::vector<std::string> offenders{};
	size_t checked{ 0 };
	for (const auto& entry : std::filesystem::recursive_directory_iterator(root))
	{
		if (!entry.is_regular_file())
		{
			continue;
		}
		const std::string ext{ entry.path().extension().string() };
		if (ext != ".h" && ext != ".cpp")
		{
			continue;
		}
		const std::string name{ entry.path().filename().string() };
		if (name.rfind("PlacementProduct", 0) == 0 || name.find(".generated.") != std::string::npos)
		{
			continue; // product の I/O 境界(float の表示値)と生成物は対象外
		}
		std::ifstream in{ entry.path(), std::ios::binary };
		std::stringstream ss{};
		ss << in.rdbuf();
		const std::string stripped{ StripCommentsAndStrings(ss.str()) };
		++checked;
		if (ContainsIdentifier(stripped, "float") || ContainsIdentifier(stripped, "double") || ContainsIdentifier(stripped, "long double"))
		{
			offenders.push_back(entry.path().string());
		}
	}
	EXPECT_GE(checked, 10u);
	EXPECT_TRUE(offenders.empty()) << [&] {
		std::string s{};
		for (const std::string& o : offenders) s += o + "\n";
		return s;
	}();
}
