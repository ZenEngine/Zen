#include <ZnUiCore/Geometry/UiGeometry.h>
#include <ZnUiCore/Widgets/UiImage.h>
#include <ZnUiCore/Widgets/UiButton.h>
#include <ZnUiCore/Input/UiEvents.h>
#include <ZnAppCore/PlatformBase/InputTypes.h>
#include <gtest/gtest.h>

#include <ZnUiCore/Dsl/UiBuilders.h>
#include <ZnUiCore/Input/UiInputDispatcher.h>
#include <ZnUiCore/Paint/UiDrawList.h>
#include <ZnUiCore/UiRoot.h>
#include <utility>

namespace
{
	using namespace zen;
	using namespace zen::ui;

	constexpr float kFrame{ 1.0f / 60.0f };

	TEST(UiLayerTest, LayersAreIndependent)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 200.0f, 200.0f });

		root.SetLayer(UiRoot::kSceneLayer, Image().Anchors(UiAnchorPreset::Fill).Build());
		root.SetLayer(UiRoot::kGameLayer, Button().PreferredSize(Vector2f{ 100.0f, 50.0f }).Build());
		root.UpdateLayout();

		UiWidget* const scene{ root.GetLayer(UiRoot::kSceneLayer) };
		ASSERT_NE(scene, nullptr);
		EXPECT_NE(root.GetLayer(UiRoot::kGameLayer), nullptr);

		// ゲームレイヤーの差し替えはシーンレイヤーに影響しない(所有者が別)。
		root.BeginFrame();
		root.BeginFrame();
		root.SetLayer(UiRoot::kGameLayer, nullptr);
		EXPECT_EQ(root.GetLayer(UiRoot::kSceneLayer), scene);
		EXPECT_TRUE(scene->IsMounted());
		EXPECT_EQ(root.GetLayer(UiRoot::kGameLayer), nullptr);
	}

	TEST(UiLayerTest, FrontLayerWinsHitTest)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 200.0f, 200.0f });

		auto sceneImage{ Image().Anchors(UiAnchorPreset::Fill).Build() };
		UiImage* const scenePtr{ sceneImage.get() };
		root.SetLayer(UiRoot::kSceneLayer, std::move(sceneImage));

		int clicks{ 0 };
		auto button{ Button().PreferredSize(Vector2f{ 100.0f, 50.0f }).OnClick([&] { ++clicks; }).Build() };
		UiButton* const buttonPtr{ button.get() };
		root.SetLayer(UiRoot::kGameLayer, Overlay().Children(std::move(button)).Build());
		root.UpdateLayout();

		UiInputDispatcher& dispatcher{ root.GetInputDispatcher() };
		// ボタン上(手前レイヤー)はボタンが勝つ。
		dispatcher.QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Down, Vector2f{ 50.0f, 25.0f }, MouseButton::Left });
		dispatcher.QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Up, Vector2f{ 50.0f, 25.0f }, MouseButton::Left });
		dispatcher.Dispatch(kFrame);
		EXPECT_EQ(clicks, 1);
		EXPECT_EQ(dispatcher.GetFocusManager().GetFocused(), buttonPtr);

		// ボタン外は奥のシーンレイヤーに当たる(HUD が全面を塞がない)。
		dispatcher.QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Move, Vector2f{ 150.0f, 150.0f }, MouseButton::Left });
		dispatcher.Dispatch(kFrame);
		EXPECT_EQ(dispatcher.GetHovered(), scenePtr);
	}

	TEST(UiLayerTest, PaintOrderIsBackToFront)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 100.0f, 100.0f });
		root.SetLayer(UiRoot::kSceneLayer, Image().Anchors(UiAnchorPreset::Fill).Build());
		root.SetLayer(UiRoot::kDebugLayer, Image().PreferredSize(Vector2f{ 10.0f, 10.0f }).Build());
		root.UpdateLayout();

		UiDrawList drawList{};
		ASSERT_TRUE(root.PaintIfNeeded(drawList));
		// 2つのクアッド(奥→手前の順)が記録されている。
		EXPECT_EQ(drawList.Vertices().size(), 8u);
	}

	TEST(UiLayerTest, NavigationStaysInTopmostLayer)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 200.0f, 200.0f });

		auto hudButton{ Button().PreferredSize(Vector2f{ 100.0f, 30.0f }).Build() };
		UiButton* const hudPtr{ hudButton.get() };
		root.SetLayer(UiRoot::kSceneLayer, Overlay().Children(std::move(hudButton)).Build());

		auto menuButton{ Button().PreferredSize(Vector2f{ 100.0f, 30.0f }).Build() };
		UiButton* const menuPtr{ menuButton.get() };
		root.SetLayer(UiRoot::kDebugLayer, Overlay().Children(std::move(menuButton)).Build());
		root.UpdateLayout();

		// ナビは最前面レイヤー内で回る(背後レイヤーのボタンへ抜けない)。
		UiFocusManager& focus{ root.GetInputDispatcher().GetFocusManager() };
		focus.Navigate(UiNavAction::Down, root.GetTopmostLayer());
		EXPECT_EQ(focus.GetFocused(), menuPtr);
		focus.Navigate(UiNavAction::Down, root.GetTopmostLayer());
		EXPECT_EQ(focus.GetFocused(), menuPtr);	// wrap して自分に戻る
		EXPECT_NE(focus.GetFocused(), hudPtr);
	}
}
