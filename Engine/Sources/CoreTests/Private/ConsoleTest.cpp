#include <gtest/gtest.h>

#include <ZnCore/Console/Console.h>

#include <vector>

namespace
{
	// CVarはConsoleRegistryに生ポインタで自己登録され、デストラクタでは登録解除されない
	// (エンジンでは静的寿命が前提)。テストでも必ず静的寿命で持つこと(スタック上に作ると
	// 破棄後にレジストリがダングリングを参照してしまう)。
	zen::CVarInt g_int{ u8"zentest.int", 5, u8"test int" };
	zen::CVarBool g_bool{ u8"zentest.bool", false, u8"test bool" };
	zen::CVarFloat g_float{ u8"zentest.float", 1.0f, u8"test float" };
	zen::CVarInt g_readOnly{ u8"zentest.readonly", 7, u8"ro", zen::CVarFlags::ReadOnly };
	zen::CVarInt g_priority{ u8"zentest.priority", 0, u8"prio" };
	zen::CVarInt g_compAlpha{ u8"zentest.complete.alpha", 0, u8"a" };
	zen::CVarInt g_compBeta{ u8"zentest.complete.beta", 0, u8"b" };

	using zen::ConsoleRegistry;
	using zen::CVarSetBy;

	[[nodiscard]] bool Contains(const std::vector<zen::String>& items, zen::StringView value)
	{
		for (const zen::String& item : items)
		{
			if (item == value) { return true; }
		}
		return false;
	}

	TEST(ConsoleTest, GetSetNumeric)
	{
		g_int.Set(5);
		EXPECT_EQ(g_int.Get(), 5);
		g_int.Set(42);
		EXPECT_EQ(g_int.Get(), 42);
	}

	TEST(ConsoleTest, SetFromStringParsesTypes)
	{
		EXPECT_TRUE(g_int.SetFromString(u8"123", CVarSetBy::Console));
		EXPECT_EQ(g_int.Get(), 123);

		EXPECT_TRUE(g_float.SetFromString(u8"2.5", CVarSetBy::Console));
		EXPECT_FLOAT_EQ(g_float.Get(), 2.5f);
	}

	TEST(ConsoleTest, ParseBoolVariants)
	{
		for (const char8_t* truthy : { u8"1", u8"true", u8"on", u8"TRUE", u8"On" })
		{
			ASSERT_TRUE(g_bool.SetFromString(truthy, CVarSetBy::Console)) << "input failed";
			EXPECT_TRUE(g_bool.Get());
		}
		for (const char8_t* falsy : { u8"0", u8"false", u8"off", u8"FALSE" })
		{
			ASSERT_TRUE(g_bool.SetFromString(falsy, CVarSetBy::Console));
			EXPECT_FALSE(g_bool.Get());
		}
		// 不正値は拒否し、値を変えない。
		g_bool.Set(true);
		EXPECT_FALSE(g_bool.SetFromString(u8"maybe", CVarSetBy::Console));
		EXPECT_TRUE(g_bool.Get());
	}

	TEST(ConsoleTest, ReadOnlyRejectsConsoleSet)
	{
		EXPECT_FALSE(g_readOnly.SetFromString(u8"99", CVarSetBy::Console));
		EXPECT_EQ(g_readOnly.Get(), 7);
	}

	TEST(ConsoleTest, SetByPriorityBlocksLowerPriority)
	{
		// まずConsole(最高優先)で設定 → 以降の低優先は無視される。
		g_priority.Set(100, CVarSetBy::Console);
		EXPECT_EQ(g_priority.Get(), 100);
		g_priority.Set(1, CVarSetBy::Config); // Config < Console
		EXPECT_EQ(g_priority.Get(), 100);     // 変わらない
	}

	TEST(ConsoleTest, FindCVarIsCaseInsensitive)
	{
		EXPECT_NE(ConsoleRegistry::Get().FindCVar(u8"ZENTEST.INT"), nullptr);
		EXPECT_NE(ConsoleRegistry::Get().FindCVar(u8"zentest.int"), nullptr);
		EXPECT_EQ(ConsoleRegistry::Get().FindCVar(u8"zentest.doesnotexist"), nullptr);
	}

	TEST(ConsoleTest, ExecuteSetsAndReports)
	{
		const zen::String result{ ConsoleRegistry::Get().Execute(u8"zentest.int 77") };
		EXPECT_EQ(g_int.Get(), 77);
		EXPECT_TRUE(result.Contains(u8"77")); // "zentest.int = 77" 形式

		const zen::String unknown{ ConsoleRegistry::Get().Execute(u8"zentest.nope") };
		EXPECT_TRUE(unknown.Contains(u8"zentest.nope"));
	}

	TEST(ConsoleTest, CompletionsPrefixCaseInsensitive)
	{
		const std::vector<zen::String> results{ ConsoleRegistry::Get().GetCompletions(u8"ZENTEST.COMPLETE.") };
		EXPECT_TRUE(Contains(results, u8"zentest.complete.alpha"));
		EXPECT_TRUE(Contains(results, u8"zentest.complete.beta"));
	}
}
