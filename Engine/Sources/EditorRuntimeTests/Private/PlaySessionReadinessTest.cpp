#include <gtest/gtest.h>

#include <ZnEditorRuntime/EditorEngine.h>
#include <ZnEditorRuntime/PlaySessionSubsystem.h>
#include <ZnEngine/Assets/ResPrefab.h>
#include <ZnEngine/Assets/ResourceLoadRequest.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZenTesting/TempDirectory.h>

#include <cstdint>
#include <string>
#include <string_view>

// Play 前に資産の閉包を揃える(Docs/Design/PlayPathUnificationPlan.md D2)。PlaySessionSubsystem は Play の要求を受けても、
// 編集中の World が参照する資産が着くまで GameWorld を作らない(= BeginPlay の時点で Hard 参照は揃っている)。
// 上限(CVar play.ReadyTimeoutSeconds)を超えたら Play を始めず Failed + 理由(未着の資産)。読めなかった資産は待たない。
using namespace zen;

namespace
{
	/** 資産参照を 1 つ持つ probe(手書き reflection)。 */
	class ReadinessProbeComponent final : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		TResourcePtr<ResPrefab> asset{};
	};

	ZEN_BEGIN_REFLECT_CLASS(ReadinessProbeComponent)
		ZEN_REFLECT_SUPER(EntityComponent)
		ZEN_REFLECT_FIELD(asset)
	ZEN_END_REFLECT(ReadinessProbeComponent)

	/** CVar をテストの間だけ変える。 */
	class ScopedTimeout final
	{
	public:
		explicit ScopedTimeout(const char8_t* value)
		{
			std::u8string line{ u8"play.ReadyTimeoutSeconds " };
			line += value;
			(void)ConsoleRegistry::Get().Execute(StringView{ line.data(), line.size() });
		}
		~ScopedTimeout() { (void)ConsoleRegistry::Get().Execute(StringView{ u8"play.ReadyTimeoutSeconds 120" }); }
	};

	struct PlayFixture final
	{
		TickScheduler ticks{};
		ResourceManager resources{};
		World world{};
		EditorEngine editor{};
		PlaySessionSubsystem* play{ nullptr };
		int32_t entered{ 0 };
		int32_t exited{ 0 };

		PlayFixture()
		{
			editor.RegisterSubsystem<PlaySessionSubsystem>(ticks);
			EXPECT_TRUE(editor.InitializeSubsystems());
			play = editor.GetSubsystem<PlaySessionSubsystem>();
			play->SetPlayHandlers([this] { ++entered; }, [this] { ++exited; });
			play->SetReadinessSources([this]() -> World* { return &world; }, &resources);
		}
		~PlayFixture() { editor.DeinitializeSubsystems(); }

		void Frame()
		{
			ticks.Tick(TickGroup::FrameBegin, TickInfo{});
		}

		void Reference(const Guid& id)
		{
			const EntityHandle handle{ world.CreateEntity("probe") };
			auto* probe{ new ReadinessProbeComponent() };
			probe->asset = TResourcePtr<ResPrefab>{ id };
			world.GetEntity(handle)->AddComponent(probe);
		}
	};
}

TEST(PlaySessionReadinessTest, ArrivedAssetsStartPlayOnTheFirstFrame)
{
	PlayFixture f{};
	ResPrefab prefab{};
	const std::byte cooked[4]{};
	prefab.SetCookedEntities(Span<const std::byte>{ cooked, sizeof(cooked) });
	const TResourcePtr<ResPrefab> ready{ f.resources.AddProcedural(std::move(prefab)) };
	f.Reference(ready->SourceGuid());

	f.play->RequestPlay();
	f.Frame();
	EXPECT_EQ(f.entered, 1);
	EXPECT_TRUE(f.play->IsPlaying());
	EXPECT_EQ(f.play->GetStartState(), PlayStartState::Playing);
	f.play->RequestStop();
	f.Frame();
	EXPECT_EQ(f.exited, 1);
	EXPECT_EQ(f.play->GetStartState(), PlayStartState::Idle);
}

TEST(PlaySessionReadinessTest, PlayWaitsWhileAnAssetIsLoadingAndStartsOnceItSettles)
{
	PlayFixture f{};
	const zen::test::TempDirectory scratch{ "ZenPlaySessionReadinessTest" };
	const std::u8string missing{ (scratch / "missing.znasset").u8string() };
	const ResourceId id{ Guid{ 0x1234u, 0xD2u } };
	f.resources.RegisterAssetPath(id, missing);
	f.Reference(id.value);

	f.play->RequestPlay();
	for (int32_t frame{ 0 }; frame < 3; ++frame)
	{
		f.Frame(); // 読み込みは誰もポンプしていない = キューに乗ったまま
		EXPECT_EQ(f.entered, 0) << "資産が着く前に Play を始めない";
		EXPECT_EQ(f.play->GetStartState(), PlayStartState::WaitingForAssets);
	}
	// 読み込みが終端まで進む(この資産はファイルが無い = 読めなかった。待っても来ないので待たない = Warning で始める)。
	{
		const ResourceLoadRequestPtr request{ f.resources.Load(Span<const ResourceId>{ &id, 1 }) };
		request->Wait();
	}
	f.Frame();
	EXPECT_EQ(f.entered, 1);
	EXPECT_EQ(f.play->GetStartState(), PlayStartState::Playing);
}

TEST(PlaySessionReadinessTest, TimeoutFailsThePlayWithTheUnarrivedAssetNamed)
{
	PlayFixture f{};
	const ScopedTimeout timeout{ u8"0" };
	const zen::test::TempDirectory scratch{ "ZenPlaySessionReadinessTest" };
	const std::u8string missing{ (scratch / "late.znasset").u8string() };
	const ResourceId id{ Guid{ 0x5678u, 0xD2u } };
	f.resources.RegisterAssetPath(id, missing);
	f.Reference(id.value);

	f.play->RequestPlay();
	f.Frame();
	EXPECT_EQ(f.entered, 0);
	EXPECT_FALSE(f.play->IsPlaying());
	EXPECT_EQ(f.play->GetStartState(), PlayStartState::Failed);
	const String& reason{ f.play->GetStartFailure() };
	const std::u8string_view text{ reason.GetData(), reason.Len() };
	EXPECT_NE(text.find(std::u8string_view{ missing }), std::u8string_view::npos) << "理由に未着の資産の場所が入る";
	EXPECT_NE(text.find(u8"play.ReadyTimeoutSeconds"), std::u8string_view::npos);

	// 要求は捨てられている(次の Frame で勝手に始まらない)。
	f.Frame();
	EXPECT_EQ(f.entered, 0);
}

TEST(PlaySessionReadinessTest, StopWhileWaitingCancelsTheRequest)
{
	PlayFixture f{};
	const zen::test::TempDirectory scratch{ "ZenPlaySessionReadinessTest" };
	const std::u8string missing{ (scratch / "slow.znasset").u8string() };
	const ResourceId id{ Guid{ 0x9ABCu, 0xD2u } };
	f.resources.RegisterAssetPath(id, missing);
	f.Reference(id.value);

	f.play->RequestPlay();
	f.Frame();
	EXPECT_EQ(f.play->GetStartState(), PlayStartState::WaitingForAssets);
	f.play->RequestStop();
	f.Frame();
	EXPECT_EQ(f.play->GetStartState(), PlayStartState::Idle);
	EXPECT_EQ(f.entered, 0);
	EXPECT_EQ(f.exited, 0);
}
