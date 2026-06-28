#include <gtest/gtest.h>

#include <ZnEngine/Commandlet/Commandlet.h>
#include <ZnEngine/Commandlet/CommandletHost.h>
#include <ZnCore/Misc/CommandLine.h>
#include <ZnCore/Reflection/TypeInfo.h>

// CommandletHost の発見(reflection)→ 構築(ConstructAt)→ 実行 → 破棄の一連を検証する。
// テスト用コマンドレットは本 exe 側で定義・登録され、Engine.dll の Host が同一 TypeRegistry を介して発見する
// (= クロスモジュールの登録・名前解決・Commandlet::StaticTypeInfo の export 解決まで含めた実証)。
namespace
{
	class HostProbeCommandlet : public zen::Commandlet
	{
		ZEN_REFLECT_BODY();
	public:
		int Run(const zen::CommandLine& /*args*/) override
		{
			s_runCount += 1;
			return 123;
		}

		static int s_runCount;
	};

	int HostProbeCommandlet::s_runCount = 0;

	ZEN_BEGIN_REFLECT(HostProbeCommandlet)
		ZEN_REFLECT_SUPER(zen::Commandlet)
	ZEN_END_REFLECT(HostProbeCommandlet)

	TEST(CommandletHostTest, RunsCommandletBySuffixStrippedName)
	{
		HostProbeCommandlet::s_runCount = 0;
		const zen::CommandLine args{};

		const int exitCode{ zen::CommandletHost::Run(zen::StringView{ u8"HostProbe" }, args) };

		EXPECT_EQ(exitCode, 123);
		EXPECT_EQ(HostProbeCommandlet::s_runCount, 1);
	}

	TEST(CommandletHostTest, RunsCommandletByFullTypeName)
	{
		HostProbeCommandlet::s_runCount = 0;
		const zen::CommandLine args{};

		const int exitCode{ zen::CommandletHost::Run(zen::StringView{ u8"HostProbeCommandlet" }, args) };

		EXPECT_EQ(exitCode, 123);
		EXPECT_EQ(HostProbeCommandlet::s_runCount, 1);
	}

	TEST(CommandletHostTest, ReturnsNotFoundForUnknownName)
	{
		const zen::CommandLine args{};

		const int exitCode{ zen::CommandletHost::Run(zen::StringView{ u8"NoSuchCommandlet" }, args) };

		EXPECT_EQ(exitCode, zen::CommandletHost::kNotFound);
	}
}
