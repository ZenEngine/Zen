#include <ZnScripting/ScriptHost.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnEngine/ViewPresentation.h>
#include <ZnEngine/CameraState.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <vector>
#include "ScriptTestManagedDirectory.h"

// 画面フェード + 見え方の先読み(interop v37。VideoMemoryBudget.md §8.2 段階 5)が C#(Screen / Camera.*Prefetch*)から
// native の IViewPresentation まで届くか。C# 側(SelfTest/PresentationProbeScript.cs)が呼び、結果を transform に書く。
namespace zen::test
{
	namespace
	{
		constexpr char8_t kProbeType[]{ u8"ZenManaged.SelfTest.PresentationProbeScript" };

		/** 記録するだけの偽物(チケット 7 = Degraded と答える)。 */
		class FakePresentation final : public IViewPresentation
		{
		public:
			ScreenFade* GetScreenFade(const int32_t view) override { return view == 0 ? &fade : nullptr; }
			uint32_t PrefetchCamera(int32_t, const CameraState&, float) override
			{
				++prefetchCalls;
				return 99;
			}
			ViewPrefetchStatus GetPrefetchStatus(const uint32_t ticket) const override
			{
				return ticket == 7 ? ViewPrefetchStatus::Degraded : ViewPrefetchStatus::Unknown;
			}
			void CancelPrefetch(const uint32_t ticket) override { cancelled.push_back(ticket); }

			ScreenFade fade{};
			uint32_t prefetchCalls{ 0 };
			std::vector<uint32_t> cancelled{};
		};
	}

	TEST(ScriptPresentationTest, CSharpScreenFadeAndPrefetchReachNative)
	{
		World world{};
		TickScheduler scheduler{};
		ScriptHost host{ world, scheduler };
		if (!host.Initialize(zen::test::ScriptTestHostDesc()))
		{
			FAIL() << "ZenManaged.dll が見つかりません(dotnet build Engine/Sources/Managed/ZenManaged)。";
		}
		FakePresentation presentation{};
		SetViewPresentation(&presentation);
		{
			const std::unique_ptr<ScriptComponentSink> sink{ host.CreateSink() };
			const EntityHandle id{ world.CreateEntity("presentation-probe") };
			Entity* entity{ world.GetEntity(id) };
			entity->AddComponent(new TransformComponent());
			sink->OnScriptAttached(id, StringView{ kProbeType }, {});
			scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = 1.0f / 60.0f, .frameNumber = 1 });
			const auto& translation{ entity->FindComponentByType<TransformComponent>()->GetLocalTranslation() };
			EXPECT_GT(translation.GetY(), 0.0f) << "プローブが走っていない";
			EXPECT_FLOAT_EQ(translation.GetX(), translation.GetY()) << "C# の Screen / Camera 先読みが native と食い違う("
				<< translation.GetX() << "/" << translation.GetY() << ")";
			EXPECT_FLOAT_EQ(translation.GetZ(), static_cast<float>(ViewPrefetchStatus::Degraded));
			// C# の呼び出しが native の状態に反映されている(暗転明けはテクスチャ待ち・打ち切りは 7 番)。
			EXPECT_EQ(presentation.fade.GetPhase(), ScreenFade::Phase::WaitingForTextures);
			EXPECT_TRUE(presentation.fade.TakeTextureWaitRequest());
			ASSERT_EQ(presentation.cancelled.size(), 1u);
			EXPECT_EQ(presentation.cancelled[0], 7u);
			EXPECT_EQ(presentation.prefetchCalls, 0u) << "カメラ添付の無い World で先読みを出した";
			sink->OnScriptDetached(id, StringView{ kProbeType });
		}
		SetViewPresentation(nullptr);
		host.Shutdown();
	}
}
