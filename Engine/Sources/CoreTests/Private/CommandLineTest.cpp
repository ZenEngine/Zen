#include <gtest/gtest.h>

#include <ZnCore/Misc/CommandLine.h>
#include <ZnCore/Hal/PlatformMisc.h>

#include <array>
#include <iterator>

namespace
{
#if defined(_WIN32)
	// 生のコマンドライン文字列からの探索(テスト exe・ライブラリの奥が、起動時の指定を環境変数ではなく引数から読むための口)。
	TEST(CommandLineTest, FindOptionInRawCommandLine)
	{
		using zen::PlatformMisc;
		wchar_t value[64]{};

		// 値なし / 値あり / 無い。
		const wchar_t* const plain{ L"\"C:\\bin\\Zen-Tests.exe\" --gtest_brief=1 --require-gpu --crash-dump-dir=C:\\out\\crash" };
		EXPECT_TRUE(PlatformMisc::FindOptionInCommandLine(plain, L"--require-gpu", nullptr, 0));
		EXPECT_TRUE(PlatformMisc::FindOptionInCommandLine(plain, L"--require-gpu", value, std::size(value)));
		EXPECT_STREQ(value, L"");
		EXPECT_TRUE(PlatformMisc::FindOptionInCommandLine(plain, L"--crash-dump-dir", value, std::size(value)));
		EXPECT_STREQ(value, L"C:\\out\\crash");
		EXPECT_FALSE(PlatformMisc::FindOptionInCommandLine(plain, L"--require-rt", value, std::size(value)));
		EXPECT_STREQ(value, L"");

		// 空白を含む値: トークン全体を囲む形と、値だけを囲む形。末尾の \ は値に残る。
		const wchar_t* const quoted{ L"exe \"--crash-dump-dir=C:\\my out\\crash\" --other=\"a b\\\" tail" };
		EXPECT_TRUE(PlatformMisc::FindOptionInCommandLine(quoted, L"--crash-dump-dir", value, std::size(value)));
		EXPECT_STREQ(value, L"C:\\my out\\crash");
		EXPECT_TRUE(PlatformMisc::FindOptionInCommandLine(quoted, L"--other", value, std::size(value)));
		EXPECT_STREQ(value, L"a b\\");
		EXPECT_TRUE(PlatformMisc::FindOptionInCommandLine(L"exe \"--flag\"", L"--flag", nullptr, 0));

		// 前方一致しただけの別のオプション・値の中の文字列・トークンの途中は拾わない。
		const wchar_t* const lookalike{ L"exe --require-gpu-later --note=--require-gpu x--require-gpu" };
		EXPECT_FALSE(PlatformMisc::FindOptionInCommandLine(lookalike, L"--require-gpu", nullptr, 0));

		// 収まらない値は false(切り詰めて返さない)。
		wchar_t small[4]{ L'x', L'x', L'x', L'\0' };
		EXPECT_FALSE(PlatformMisc::FindOptionInCommandLine(plain, L"--crash-dump-dir", small, std::size(small)));
		EXPECT_STREQ(small, L"");
		EXPECT_TRUE(PlatformMisc::FindOptionInCommandLine(L"exe --k=abc", L"--k", small, std::size(small)));
		EXPECT_STREQ(small, L"abc");

		EXPECT_FALSE(PlatformMisc::FindOptionInCommandLine(nullptr, L"--k", nullptr, 0));
		EXPECT_FALSE(PlatformMisc::FindOptionInCommandLine(L"exe --k", L"", nullptr, 0));
	}
#endif

	TEST(CommandLineTest, ParsesFlagsValuesAndPositionals)
	{
		zen::CommandLine commandLine{};
		const std::array arguments{
			zen::StringView{ u8"--verbose" },
			zen::StringView{ u8"--project=Sample" },
			zen::StringView{ u8"build" },
		};

		ASSERT_TRUE(commandLine.Parse(arguments));
		EXPECT_TRUE(commandLine.HasOption(u8"verbose"));
		EXPECT_EQ(commandLine.GetOptionValue(u8"verbose"), zen::StringView{});
		EXPECT_EQ(commandLine.GetOptionValue(u8"project"), zen::StringView{ u8"Sample" });
		ASSERT_EQ(commandLine.GetNumPositionals(), 1u);
		EXPECT_EQ(commandLine.GetPositional(0), zen::StringView{ u8"build" });
	}

	TEST(CommandLineTest, DoesNotConsumeWhitespaceSeparatedValues)
	{
		zen::CommandLine commandLine{};
		const std::array arguments{
			zen::StringView{ u8"--project" },
			zen::StringView{ u8"Sample" },
		};

		ASSERT_TRUE(commandLine.Parse(arguments));
		EXPECT_EQ(commandLine.GetOptionValue(u8"project"), zen::StringView{});
		EXPECT_EQ(commandLine.GetPositional(0), zen::StringView{ u8"Sample" });
	}

	TEST(CommandLineTest, PreservesCommaAndSemicolonInValues)
	{
		zen::CommandLine commandLine{};
		const std::array arguments{
			zen::StringView{ u8"--paths=One,Two;Three" },
		};

		ASSERT_TRUE(commandLine.Parse(arguments));
		EXPECT_EQ(
			commandLine.GetOptionValue(u8"paths"),
			zen::StringView{ u8"One,Two;Three" });
		EXPECT_EQ(commandLine.GetNumOptionValues(u8"paths"), 1u);
	}

	TEST(CommandLineTest, KeepsDuplicateOptionsAndLastValueWins)
	{
		zen::CommandLine commandLine{};
		const std::array arguments{
			zen::StringView{ u8"--level=First" },
			zen::StringView{ u8"--level=Second" },
		};

		ASSERT_TRUE(commandLine.Parse(arguments));
		EXPECT_EQ(commandLine.GetNumOptionValues(u8"level"), 2u);
		EXPECT_EQ(commandLine.GetOptionValue(u8"level", 0), zen::StringView{ u8"First" });
		EXPECT_EQ(commandLine.GetOptionValue(u8"level", 1), zen::StringView{ u8"Second" });
		EXPECT_EQ(commandLine.GetOptionValue(u8"level"), zen::StringView{ u8"Second" });
	}

	TEST(CommandLineTest, OptionNamesAreAsciiCaseInsensitive)
	{
		zen::CommandLine commandLine{};
		const std::array arguments{
			zen::StringView{ u8"--RenderDoc=Enabled" },
		};

		ASSERT_TRUE(commandLine.Parse(arguments));
		EXPECT_TRUE(commandLine.HasOption(u8"renderdoc"));
		EXPECT_EQ(commandLine.GetOptionValue(u8"RENDERDOC"), zen::StringView{ u8"Enabled" });
	}

	TEST(CommandLineTest, DoubleDashMakesRemainingTokensPositional)
	{
		zen::CommandLine commandLine{};
		const std::array arguments{
			zen::StringView{ u8"--known=value" },
			zen::StringView{ u8"--" },
			zen::StringView{ u8"--not-an-option=value" },
			zen::StringView{ u8"-single-dash" },
		};

		ASSERT_TRUE(commandLine.Parse(arguments));
		EXPECT_FALSE(commandLine.HasOption(u8"not-an-option"));
		EXPECT_EQ(commandLine.GetPositional(0), zen::StringView{ u8"--not-an-option=value" });
		EXPECT_EQ(commandLine.GetPositional(1), zen::StringView{ u8"-single-dash" });
	}

	TEST(CommandLineTest, SingleDashArgumentsArePositional)
	{
		zen::CommandLine commandLine{};
		const std::array arguments{
			zen::StringView{ u8"-legacy=value" },
		};

		ASSERT_TRUE(commandLine.Parse(arguments));
		EXPECT_FALSE(commandLine.HasOption(u8"legacy"));
		EXPECT_EQ(commandLine.GetPositional(0), zen::StringView{ u8"-legacy=value" });
	}

	TEST(CommandLineTest, RejectsEmptyOptionNameAndClearsPartialResult)
	{
		zen::CommandLine commandLine{};
		const std::array arguments{
			zen::StringView{ u8"--valid=value" },
			zen::StringView{ u8"--=invalid" },
		};

		EXPECT_FALSE(commandLine.Parse(arguments));
		EXPECT_TRUE(commandLine.HasError());
		EXPECT_TRUE(commandLine.GetArguments().empty());
	}

	TEST(CommandLineTest, ArgvParsingSkipsExecutableByDefault)
	{
		zen::CommandLine commandLine{};
		const char* arguments[]{
			"Zen-Entry",
			"--mode=game",
			"MapName",
		};

		ASSERT_TRUE(commandLine.Parse(3, arguments));
		EXPECT_EQ(commandLine.GetOptionValue(u8"mode"), zen::StringView{ u8"game" });
		EXPECT_EQ(commandLine.GetPositional(0), zen::StringView{ u8"MapName" });
		EXPECT_EQ(commandLine.GetNumPositionals(), 1u);
	}
}
