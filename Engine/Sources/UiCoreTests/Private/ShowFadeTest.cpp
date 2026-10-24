#include <ZnUiCore/Signals/UiState.h>
#include <ZnUiCore/Widgets/UiImage.h>
#include <ZnUiCore/Animation/UiEasing.h>
#include <gtest/gtest.h>

#include <ZnUiCore/Dsl/UiBuilders.h>
#include <ZnUiCore/UiRoot.h>
#include <utility>

namespace
{
	using namespace zen;
	using namespace zen::ui;

	struct FadeFixture final
	{
		UiRoot root{};
		UiState<bool> shown{ true };
		UiImage* inner{ nullptr };
		UiShow* show{ nullptr };

		FadeFixture()
		{
			root.SetViewportSize(Vector2f{ 200.0f, 200.0f });
			auto image{ Image().PreferredSize(Vector2f{ 100.0f, 50.0f }).Build() };
			inner = image.get();
			auto built{ Show([this] { return shown.Get(); })
				.Transition(UiShow::kOpacityProperty, 0.2f, UiEasing::Linear)
				.Children(std::move(image)).Build() };
			show = built.get();
			root.SetContent(std::move(built));
			root.UpdateLayout();
		}

		void Frame(const float deltaSeconds)
		{
			root.GetScheduler().Flush();
			root.TickAnimations(deltaSeconds);
			root.UpdateLayout();
		}
	};

	TEST(UiShowFade, EnterFadesFromZero)
	{
		FadeFixture fixture{};
		// 初回マウント時: 0 から 1 へフェードイン。
		EXPECT_TRUE(fixture.inner->IsMounted());
		EXPECT_FLOAT_EQ(fixture.show->GetPaintOpacity(), 0.0f);
		fixture.Frame(0.1f);
		EXPECT_FLOAT_EQ(fixture.show->GetPaintOpacity(), 0.5f);
		fixture.Frame(0.2f);
		EXPECT_FLOAT_EQ(fixture.show->GetPaintOpacity(), 1.0f);
	}

	TEST(UiShowFade, ExitFadeDefersUnmount)
	{
		FadeFixture fixture{};
		fixture.Frame(0.3f);	// 登場フェード完了

		fixture.shown.Set(false);
		fixture.Frame(0.1f);
		// 退場フェード中: マウント・レイアウトは維持したまま薄くなる。
		EXPECT_TRUE(fixture.inner->IsMounted());
		EXPECT_FLOAT_EQ(fixture.show->GetPaintOpacity(), 0.5f);
		EXPECT_EQ(fixture.show->GetChildren().size(), 1u);

		// フェード完了フレームで遅延 unmount が確定する。
		fixture.Frame(0.15f);
		EXPECT_FALSE(fixture.inner->IsMounted());
		EXPECT_EQ(fixture.show->GetChildren().size(), 0u);
	}

	TEST(UiShowFade, ReShowDuringExitBlendsBack)
	{
		FadeFixture fixture{};
		fixture.Frame(0.3f);

		fixture.shown.Set(false);
		fixture.Frame(0.1f);	// 0.5 まで退場
		EXPECT_FLOAT_EQ(fixture.show->GetPaintOpacity(), 0.5f);

		// 退場途中の再表示: unmount されず、今の薄さから 1 へ繋がる(中断可能)。
		fixture.shown.Set(true);
		fixture.Frame(0.1f);	// 0.5 → 1.0 の半分
		EXPECT_TRUE(fixture.inner->IsMounted());
		EXPECT_FLOAT_EQ(fixture.show->GetPaintOpacity(), 0.75f);
		fixture.Frame(0.2f);
		EXPECT_FLOAT_EQ(fixture.show->GetPaintOpacity(), 1.0f);
		// 遅延 unmount は取り消されている。
		fixture.Frame(1.0f);
		EXPECT_TRUE(fixture.inner->IsMounted());
	}
}
