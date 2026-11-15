#include <ZnCore/Strings/String.h>
#include <gtest/gtest.h>
#include <ZnCore/Containers/Span.h>

#include <ZnCore/Console/Console.h>

#include <vector>

namespace
{
	// CVar は ConsoleRegistry にコンストラクタで自己登録し、デストラクタで登録解除する(寿命一致)。
	// 以下は複数テストで共有するため静的寿命で持つ。
	zen::CVarInt g_int{ u8"zentest.int", 5, u8"test int" };
	zen::CVarBool g_bool{ u8"zentest.bool", false, u8"test bool" };
	zen::CVarFloat g_float{ u8"zentest.float", 1.0f, u8"test float" };
	zen::CVarInt g_readOnly{ u8"zentest.readonly", 7, u8"ro", zen::CVarFlags::ReadOnly };
	zen::CVarInt g_priority{ u8"zentest.priority", 0, u8"prio" };
	zen::CVarInt g_compAlpha{ u8"zentest.complete.alpha", 0, u8"a" };
	zen::CVarInt g_compBeta{ u8"zentest.complete.beta", 0, u8"b" };
	zen::CVarInt g_compHidden{
		u8"zentest.complete.hidden", 0, u8"hidden", zen::CVarFlags::Hidden };
	zen::CVarInt g_callback{ u8"zentest.callback", 1, u8"callback help" };
	zen::CVarString g_string{ u8"zentest.string", u8"initial", u8"string help" };
	zen::CVarString g_stringCallback{ u8"zentest.string.callback", u8"initial", u8"string callback help" };
	zen::CVarString g_readOnlyString{
		u8"zentest.string.readonly", u8"fixed", u8"ro", zen::CVarFlags::ReadOnly };

	int g_commandCallCount{ 0 };
	std::vector<zen::String> g_commandArguments{};
	zen::ConsoleCommand g_command{
		u8"zentest.command",
		u8"command help",
		[](zen::Span<const zen::StringView> args)
		{
			++g_commandCallCount;
			g_commandArguments.clear();
			for (const zen::StringView argument : args)
			{
				g_commandArguments.emplace_back(argument);
			}
		}
	};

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

	// 登録はコンストラクタ・解除はデストラクタ(寿命一致)。スコープを抜けた CVar/コマンドは登録簿から消え、
	// 名前引きも走査も解放済みオブジェクトへ触れない(プラグイン DLL アンロード後のクラッシュの回帰テスト)。
	TEST(ConsoleTest, DestructorUnregistersCVarAndCommand)
	{
		zen::ConsoleRegistry& registry{ zen::ConsoleRegistry::Get() };
		const size_t cvarsBefore{ registry.CVarCount() };
		const size_t commandsBefore{ registry.CommandCount() };
		{
			zen::CVarInt scoped{ u8"test.ScopedCVar", 7, u8"scoped" };
			zen::ConsoleCommand scopedCommand{ u8"test.ScopedCommand", u8"scoped", [](zen::Span<const zen::StringView>) {} };
			EXPECT_EQ(registry.CVarCount(), cvarsBefore + 1);
			EXPECT_EQ(registry.CommandCount(), commandsBefore + 1);
			EXPECT_EQ(registry.FindCVar(u8"test.ScopedCVar"), &scoped);
			EXPECT_EQ(registry.FindCommand(u8"test.ScopedCommand"), &scopedCommand);
		}
		EXPECT_EQ(registry.CVarCount(), cvarsBefore);
		EXPECT_EQ(registry.CommandCount(), commandsBefore);
		EXPECT_EQ(registry.FindCVar(u8"test.ScopedCVar"), nullptr);
		EXPECT_EQ(registry.FindCommand(u8"test.ScopedCommand"), nullptr);

		// 走査も解放済みへ触れない(全件の名前を読めること)。
		size_t visited{ 0 };
		registry.ForEachCVar([&](const zen::ICVar& cvar) { visited += cvar.GetName() != nullptr ? 1 : 0; });
		EXPECT_EQ(visited, cvarsBefore);
	}

	// 一時的な変更の後始末: CaptureState → Console で変更 → RestoreState で値も優先度も戻る
	// (優先度が Console のまま残ると、以後の Config / UserSettings の設定が黙って拒否される)。
	TEST(ConsoleTest, RestoreStateRestoresValueAndPriority)
	{
		zen::CVarInt cvar{ u8"zentest.restoreState", 3, u8"restore" };
		const zen::CVarState state{ cvar.CaptureState() };
		EXPECT_EQ(state.setBy, CVarSetBy::Constructor);
		ASSERT_TRUE(cvar.SetFromString(u8"9", CVarSetBy::Console));
		EXPECT_FALSE(cvar.SetFromString(u8"5", CVarSetBy::Config)) << "前提: Console の後は Config が拒否される";

		ASSERT_TRUE(cvar.RestoreState(state));
		EXPECT_EQ(cvar.Get(), 3);
		EXPECT_EQ(cvar.GetSetBy(), CVarSetBy::Constructor);
		EXPECT_TRUE(cvar.SetFromString(u8"5", CVarSetBy::Config)) << "優先度が戻っていない(Config の設定が拒否された)";
		EXPECT_EQ(cvar.Get(), 5);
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

	TEST(ConsoleTest, ExecuteWithStatusReportsFailures)
	{
		ConsoleRegistry& console{ ConsoleRegistry::Get() };
		EXPECT_TRUE(console.ExecuteWithStatus(u8"zentest.int 42").succeeded);
		EXPECT_TRUE(console.ExecuteWithStatus(u8"zentest.int").succeeded); // 照会
		EXPECT_FALSE(console.ExecuteWithStatus(u8"zentest.nope 1").succeeded); // 不明な名前
		EXPECT_FALSE(console.ExecuteWithStatus(u8"zentest.int abc").succeeded); // 型不一致
		EXPECT_FALSE(console.ExecuteWithStatus(u8"zentest.readonly 1").succeeded);
		// 優先度で拒否された設定は失敗(値は変わらない)。以前は数値 CVar だけ成功を返していた。
		g_priority.Set(100, CVarSetBy::Console);
		EXPECT_FALSE(console.ExecuteWithStatus(u8"zentest.priority 5", CVarSetBy::CommandLine).succeeded);
		EXPECT_EQ(g_priority.Get(), 100);
		EXPECT_TRUE(console.ExecuteWithStatus(u8"").succeeded); // 空行は何もしないで成功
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

	TEST(ConsoleTest, RejectsPartiallyParsedAndOutOfRangeNumbers)
	{
		g_int.Set(7, CVarSetBy::Console);
		EXPECT_FALSE(g_int.SetFromString(u8"12garbage", CVarSetBy::Console));
		EXPECT_FALSE(g_int.SetFromString(u8"", CVarSetBy::Console));
		EXPECT_FALSE(g_int.SetFromString(u8"999999999999999999999", CVarSetBy::Console));
		EXPECT_EQ(g_int.Get(), 7);

		g_float.Set(1.25f, CVarSetBy::Console);
		EXPECT_FALSE(g_float.SetFromString(u8"2.5garbage", CVarSetBy::Console));
		EXPECT_FALSE(g_float.SetFromString(u8"1e9999", CVarSetBy::Console));
		EXPECT_FLOAT_EQ(g_float.Get(), 1.25f);
	}

	TEST(ConsoleTest, StringVariablesHonorFlagsAndPriority)
	{
		EXPECT_TRUE(g_string.SetFromString(u8"config", CVarSetBy::Config));
		EXPECT_EQ(g_string.Get(), u8"config");
		EXPECT_FALSE(g_string.SetFromString(u8"constructor", CVarSetBy::Constructor));
		EXPECT_EQ(g_string.Get(), u8"config");
		EXPECT_TRUE(g_string.SetFromString(u8"console", CVarSetBy::Console));
		EXPECT_EQ(g_string.GetValueString(), u8"console");
		EXPECT_EQ(g_string.GetType(), zen::CVarType::String);
		EXPECT_EQ(g_string.GetHelp(), zen::StringView{ u8"string help" });

		EXPECT_FALSE(g_readOnlyString.SetFromString(u8"changed", CVarSetBy::Console));
		EXPECT_EQ(g_readOnlyString.Get(), u8"fixed");
	}

	TEST(ConsoleTest, CallbackAndMetadataReflectSuccessfulChanges)
	{
		int callbackCount{ 0 };
		g_callback.SetOnChanged(
			[&callbackCount](const zen::CVarInt&) { ++callbackCount; });

		g_callback.Set(2, CVarSetBy::Config);
		EXPECT_EQ(callbackCount, 1);
		g_callback.Set(3, CVarSetBy::Constructor);
		EXPECT_EQ(callbackCount, 1);
		EXPECT_EQ(g_callback.Get(), 2);
		EXPECT_EQ(g_callback.GetSetBy(), CVarSetBy::Config);
		EXPECT_EQ(g_callback.GetType(), zen::CVarType::Int);
		EXPECT_EQ(g_callback.GetFlags(), zen::CVarFlags::None);
		EXPECT_EQ(g_callback.GetValueString(), u8"2");
		g_callback.SetOnChanged({});
	}

	TEST(ConsoleTest, StringCallbackFiresOnlyForAcceptedChanges)
	{
		// 文字列 CVar の変更通知(r.SetRes が窓の大きさを変える口)。優先度で拒否された設定では呼ばない。
		int32_t callbackCount{ 0 };
		zen::String lastValue{};
		g_stringCallback.SetOnChanged(
			[&](const zen::CVarString& cvar) { ++callbackCount; lastValue = cvar.Get(); });

		EXPECT_TRUE(g_stringCallback.SetFromString(u8"commandline", CVarSetBy::CommandLine));
		EXPECT_EQ(callbackCount, 1);
		EXPECT_EQ(lastValue, u8"commandline");
		EXPECT_FALSE(g_stringCallback.SetFromString(u8"user", CVarSetBy::UserSettings)); // 弱い設定元は拒否 = 通知なし
		EXPECT_EQ(callbackCount, 1);
		(void)ConsoleRegistry::Get().Execute(u8"zentest.string.callback console"); // 結果の文字列ではなく通知と値で確かめる
		EXPECT_EQ(callbackCount, 2);
		EXPECT_EQ(lastValue, u8"console");
		g_stringCallback.SetOnChanged({});
	}

	TEST(ConsoleTest, StringValidatorRejectsWithoutRaisingPriority)
	{
		// 形式違いの値は受け付けない。値も設定元も変わらない = 弱い設定元(ユーザー設定)がその後も設定できる
		// (r.SetRes に壊れた値を渡しても、ユーザー設定の窓の大きさが固定されない)。
		zen::CVarString cvar{ u8"zentest.string.validated", u8"", u8"validated help" };
		cvar.SetValidator([](const zen::StringView value) { return value.Len() == 0 || value == zen::StringView{ u8"ok" }; });
		EXPECT_FALSE(cvar.SetFromString(u8"bad", CVarSetBy::CommandLine));
		EXPECT_EQ(cvar.Get(), u8"");
		EXPECT_EQ(cvar.GetSetBy(), CVarSetBy::Constructor);
		EXPECT_TRUE(cvar.SetFromString(u8"ok", CVarSetBy::UserSettings));
		EXPECT_EQ(cvar.Get(), u8"ok");
		EXPECT_EQ(cvar.GetSetBy(), CVarSetBy::UserSettings);
	}

	TEST(ConsoleTest, CommandsExecuteAndRegistryEnumeratesEntries)
	{
		g_commandCallCount = 0;
		g_commandArguments.clear();

		EXPECT_NE(ConsoleRegistry::Get().FindCommand(u8"ZENTEST.COMMAND"), nullptr);
		EXPECT_TRUE(ConsoleRegistry::Get().Execute(u8"zentest.command first second").Contains(u8"zentest.command"));
		ASSERT_EQ(g_commandCallCount, 1);
		ASSERT_EQ(g_commandArguments.size(), 2u);
		EXPECT_EQ(g_commandArguments[0], u8"first");
		EXPECT_EQ(g_commandArguments[1], u8"second");

		bool foundCVar{ false };
		bool foundCommand{ false };
		ConsoleRegistry::Get().ForEachCVar([&foundCVar](const zen::ICVar& variable)
		{
			foundCVar |= &variable == &g_string;
		});
		ConsoleRegistry::Get().ForEachCommand([&foundCommand](const zen::ConsoleCommand& command)
		{
			foundCommand |= &command == &g_command;
		});
		EXPECT_TRUE(foundCVar);
		EXPECT_TRUE(foundCommand);
	}

	TEST(ConsoleTest, ExecuteAndCompletionHandleBoundaryCases)
	{
		EXPECT_TRUE(ConsoleRegistry::Get().Execute(u8"").IsEmpty());
		EXPECT_TRUE(ConsoleRegistry::Get().Execute(u8"   ").IsEmpty());

		g_int.Set(41, CVarSetBy::Console);
		EXPECT_TRUE(ConsoleRegistry::Get().Execute(u8"zentest.int").Contains(u8"41"));
		EXPECT_FALSE(ConsoleRegistry::Get().Execute(u8"zentest.int invalid").IsEmpty());
		EXPECT_EQ(g_int.Get(), 41);

		const std::vector<zen::String> limited{
			ConsoleRegistry::Get().GetCompletions(u8"zentest.complete.", 1) };
		ASSERT_EQ(limited.size(), 1u);
		EXPECT_EQ(limited[0], u8"zentest.complete.alpha");

		const std::vector<zen::String> all{
			ConsoleRegistry::Get().GetCompletions(u8"zentest.complete.", 10) };
		EXPECT_FALSE(Contains(all, u8"zentest.complete.hidden"));
	}

	// 書き込みの繰り延べ: 繰り延べ中の Set は値を変えず、FlushDeferredWrites で積んだ順に入る。変更通知は適用の時に飛ぶ。
	TEST(ConsoleTest, DeferredWritesApplyOnFlushInOrder)
	{
		ConsoleRegistry& registry{ ConsoleRegistry::Get() };
		zen::CVarInt local{ u8"zentest.defer.int", 1, u8"defer" };
		zen::CVarFloat localFloat{ u8"zentest.defer.float", 0.5f, u8"defer" };
		zen::CVarString localString{ u8"zentest.defer.string", u8"before", u8"defer" };
		int32_t callbackCount{ 0 };
		int32_t seenInCallback{ 0 };
		local.SetOnChanged([&](const zen::CVarInt& cvar) { ++callbackCount; seenInCallback = cvar.Get(); });

		registry.SetDeferWrites(true);
		EXPECT_TRUE(registry.IsDeferringWrites());
		local.Set(2);
		local.Set(3);
		localFloat.Set(0.1f); // 2 進で割り切れない値がそのまま入る(文字列を経由しない)
		EXPECT_TRUE(localString.SetFromString(u8"after", CVarSetBy::Console));
		EXPECT_TRUE(registry.ExecuteWithStatus(u8"zentest.defer.int 4").succeeded);
		EXPECT_EQ(local.Get(), 1) << "繰り延べ中は値が変わらない";
		EXPECT_EQ(localFloat.Get(), 0.5f);
		EXPECT_EQ(localString.Get(), u8"before");
		EXPECT_EQ(callbackCount, 0) << "変更通知は適用の時";
		EXPECT_EQ(registry.DeferredWriteCount(), 5u);
		// 不正な値は積む前に拒否される(積まれない)。
		EXPECT_FALSE(registry.ExecuteWithStatus(u8"zentest.defer.int notanumber").succeeded);
		EXPECT_EQ(registry.DeferredWriteCount(), 5u);

		registry.FlushDeferredWrites();
		EXPECT_FALSE(registry.IsDeferringWrites());
		EXPECT_EQ(registry.DeferredWriteCount(), 0u);
		EXPECT_EQ(local.Get(), 4) << "積んだ順に適用 = 最後の値";
		EXPECT_EQ(localFloat.Get(), 0.1f);
		EXPECT_EQ(localString.Get(), u8"after");
		EXPECT_EQ(callbackCount, 3);
		EXPECT_EQ(seenInCallback, 4);

		// 繰り延べていなければ、その場で入る。
		local.Set(9);
		EXPECT_EQ(local.Get(), 9);
	}

	// 繰り延べ中の RestoreState は、値の適用の後に設定元(優先度)を戻す。積んだまま消えた CVar 宛ての書き込みは捨てる。
	TEST(ConsoleTest, DeferredRestoreStateAndUnregister)
	{
		ConsoleRegistry& registry{ ConsoleRegistry::Get() };
		zen::CVarInt local{ u8"zentest.defer.restore", 10, u8"defer" };
		const zen::CVarState original{ local.CaptureState() };
		local.Set(20, CVarSetBy::Console);
		EXPECT_EQ(local.GetSetBy(), CVarSetBy::Console);

		registry.SetDeferWrites(true);
		EXPECT_TRUE(local.RestoreState(original));
		EXPECT_EQ(local.Get(), 20) << "繰り延べ中は値が変わらない";
		EXPECT_EQ(local.GetSetBy(), CVarSetBy::Console);
		registry.FlushDeferredWrites();
		EXPECT_EQ(local.Get(), 10);
		EXPECT_EQ(local.GetSetBy(), CVarSetBy::Constructor) << "値の後に設定元も戻る";

		registry.SetDeferWrites(true);
		{
			zen::CVarInt scoped{ u8"zentest.defer.scoped", 1, u8"defer" };
			scoped.Set(2);
			EXPECT_EQ(registry.DeferredWriteCount(), 1u);
		}
		EXPECT_EQ(registry.DeferredWriteCount(), 0u) << "消えた CVar 宛ての書き込みが残っている";
		registry.FlushDeferredWrites(); // 解放済みの CVar へ触れない
	}
}
