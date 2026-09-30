// テスト用一時ディレクトリ(ZenTesting/TempDirectory.h)の約束: 実行ごとに一意・破棄で消える・
// 所有者が終了した残骸だけを後の実行が回収し(回収に失敗しても次の機会に再回収)、生きている所有者のディレクトリは消さない。
#include <gtest/gtest.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <system_error>
#include <ZenTesting/TempDirectory.h>

#if defined(_WIN32)
#include <share.h>
#endif

namespace
{
	// 掃除は名前の接頭辞で対象を選ぶので、名前ごと実行ごとに一意にする(並行実行の別プロセスの模擬残骸に触らない)。
	[[nodiscard]] std::string UniqueName()
	{
		return "ZenTempDirectoryTest" + std::to_string(std::random_device{}()) + std::to_string(std::random_device{}());
	}

	// 誰も開いていない所有者ロック付きの残骸(= 所有者は終了済み)を作る。
	[[nodiscard]] std::filesystem::path MakeAbandoned(const std::string& name, const char* suffix)
	{
		const std::filesystem::path directory{ std::filesystem::temp_directory_path() / (name + "-0-0-" + suffix) };
		EXPECT_TRUE(std::filesystem::create_directory(directory));
		EXPECT_TRUE(static_cast<bool>(std::ofstream{ directory / ".owner" }));
		EXPECT_TRUE(static_cast<bool>(std::ofstream{ directory / "leftover.bin" } << "x"));
		return directory;
	}
}

TEST(TempDirectory, EachInstanceIsUniqueAndRemovedOnDestruction)
{
	const std::string name{ UniqueName() };
	std::filesystem::path first{};
	std::filesystem::path second{};
	{
		const zen::test::TempDirectory a{ name };
		const zen::test::TempDirectory b{ name };
		first = a.Path();
		second = b.Path();
		EXPECT_NE(first, second);
		EXPECT_TRUE(std::filesystem::is_directory(first));
		EXPECT_TRUE(std::filesystem::is_directory(second));
		EXPECT_TRUE(static_cast<bool>(std::ofstream{ a / "file.bin" } << "x"));
	}
	EXPECT_FALSE(std::filesystem::exists(first));
	EXPECT_FALSE(std::filesystem::exists(second));
}

#if defined(_WIN32)
TEST(TempDirectory, SweepsAbandonedButNotLiveDirectories)
{
	const std::string name{ UniqueName() };
	const std::filesystem::path abandoned{ MakeAbandoned(name, "abandoned") };

	// 所有者ロックの無いもの(作成直後・旧形式)は触らない。
	const std::filesystem::path unowned{ std::filesystem::temp_directory_path() / (name + "-0-0-unowned") };
	ASSERT_TRUE(std::filesystem::create_directory(unowned));

	{
		const zen::test::TempDirectory live{ name };
		// 同じ名前の次の生成が掃除する。生きている live は所有者ロックを開いたままなので残る。
		const zen::test::TempDirectory next{ name };
		EXPECT_FALSE(std::filesystem::exists(abandoned)) << "所有者が終了した残骸を回収していない";
		EXPECT_TRUE(std::filesystem::exists(live.Path() / ".owner")) << "生きている所有者のディレクトリを消した";
		EXPECT_TRUE(std::filesystem::is_directory(unowned)) << "所有者ロックの無いディレクトリを消した";
	}
	std::error_code error{};
	std::filesystem::remove_all(unowned, error);
}

TEST(TempDirectory, FailedSweepIsRetriedLater)
{
	const std::string name{ UniqueName() };
	const std::filesystem::path abandoned{ MakeAbandoned(name, "locked") };

	// 中のファイルを削除共有なしで開いておく = 回収は失敗する。所有者ロックが置き直され、後で再回収できること。
	std::FILE* const blocker{ ::_wfsopen((abandoned / "leftover.bin").c_str(), L"rb", _SH_DENYNO) };
	ASSERT_NE(blocker, nullptr);
	{
		const zen::test::TempDirectory first{ name };
		EXPECT_TRUE(std::filesystem::exists(abandoned / "leftover.bin"));
		EXPECT_TRUE(std::filesystem::exists(abandoned / ".owner")) << "回収に失敗した残骸の所有者ロックが消え、二度と回収されない";
	}
	std::fclose(blocker);
	{
		const zen::test::TempDirectory second{ name };
		EXPECT_FALSE(std::filesystem::exists(abandoned)) << "ロックが外れた後に再回収していない";
	}
}
#endif
