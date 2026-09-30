// テスト用一時ディレクトリ(ZenTesting/TempDirectory.h)の約束: 実行ごとに一意・破棄で消える・
// 所有者が終了した残骸だけを後の実行が回収し、生きている所有者のディレクトリは消さない。
#include <gtest/gtest.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <ZenTesting/TempDirectory.h>

namespace
{
	constexpr const char* kName{ "ZenTempDirectoryTest" };
}

TEST(TempDirectory, EachInstanceIsUniqueAndRemovedOnDestruction)
{
	std::filesystem::path first{};
	std::filesystem::path second{};
	{
		const zen::test::TempDirectory a{ kName };
		const zen::test::TempDirectory b{ kName };
		first = a.Path();
		second = b.Path();
		EXPECT_NE(first, second);
		EXPECT_TRUE(std::filesystem::is_directory(first));
		EXPECT_TRUE(std::filesystem::is_directory(second));
		std::ofstream{ a / "file.bin" } << "x";
	}
	EXPECT_FALSE(std::filesystem::exists(first));
	EXPECT_FALSE(std::filesystem::exists(second));
}

#if defined(_WIN32)
TEST(TempDirectory, SweepsAbandonedButNotLiveDirectories)
{
	// 残骸: 所有者ロックはあるが誰も開いていない(= 所有者は終了済み)。中に消し損ねたファイル。
	std::error_code error{};
	const std::filesystem::path abandoned{ std::filesystem::temp_directory_path() / (std::string{ kName } + "-0-0-abandoned") };
	std::filesystem::remove_all(abandoned, error);
	ASSERT_TRUE(std::filesystem::create_directory(abandoned));
	std::ofstream{ abandoned / ".owner" } << "";
	std::ofstream{ abandoned / "leftover.bin" } << "x";

	// 所有者ロックの無いもの(作成直後・旧形式)は触らない。
	const std::filesystem::path unowned{ std::filesystem::temp_directory_path() / (std::string{ kName } + "-0-0-unowned") };
	std::filesystem::remove_all(unowned, error);
	ASSERT_TRUE(std::filesystem::create_directory(unowned));

	{
		const zen::test::TempDirectory live{ kName };
		// 同じ名前の次の生成が掃除する。生きている live は所有者ロックが削除を拒むので残る。
		const zen::test::TempDirectory next{ kName };
		EXPECT_FALSE(std::filesystem::exists(abandoned)) << "所有者が終了した残骸を回収していない";
		EXPECT_TRUE(std::filesystem::exists(live.Path() / ".owner")) << "生きている所有者のディレクトリを消した";
		EXPECT_TRUE(std::filesystem::is_directory(unowned)) << "所有者ロックの無いディレクトリを消した";
	}
	std::filesystem::remove_all(unowned, error);
}
#endif
