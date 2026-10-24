#include "FakeFontProvider.h"

#include <ZnUiCore/Dsl/UiBuilders.h>
#include <ZnUiCore/Input/UiInputDispatcher.h>
#include <ZnUiCore/Serialization/UiLayoutSerializer.h>
#include <ZnUiCore/UiRoot.h>
#include <ZnUiCore/Widgets/UiButton.h>
#include <ZnUiCore/Widgets/UiScreenStack.h>
#include <gtest/gtest.h>

#include <memory>
#include <utility>

namespace
{
	using namespace zen;
	using namespace zen::ui;

	constexpr float kFrame{ 1.0f / 60.0f };

	struct Fixture final
	{
		FakeFontProvider font;
		UiRoot root;
		UiScreenStack* screens{ nullptr };

		Fixture()
		{
			root.SetFontProvider(&font);
			root.SetViewportSize(Vector2f{ 400.0f, 300.0f });
			root.BeginFrame();
			screens = &root.InstallScreenStack(std::make_unique<UiScreenStack>());
		}

		UiInputDispatcher& Dispatcher() { return root.GetInputDispatcher(); }
		UiWidget* Focused() { return Dispatcher().GetFocusManager().GetFocused(); }
		void Layout() { root.UpdateLayout(); }
		void Key(const zen::Key key)
		{
			(void)Dispatcher().QueueKeyEvent(UiKeyEvent{ .key = key });
			Dispatcher().Dispatch(kFrame);
		}
		void Click(const Vector2f p)
		{
			(void)Dispatcher().QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Down, p, MouseButton::Left });
			Dispatcher().Dispatch(kFrame);
			(void)Dispatcher().QueuePointerEvent(UiPointerEvent{ UiPointerEventType::Up, p, MouseButton::Left });
			Dispatcher().Dispatch(kFrame);
		}
	};

	/** ボタン 2 つを縦に並べた画面(ボタンは 100x40、(0,0) と (0,40))。 */
	struct MenuScreen final
	{
		std::unique_ptr<UiScreen> screen{ std::make_unique<UiScreen>() };
		UiButton* first{ nullptr };
		UiButton* second{ nullptr };
		int clicks{ 0 };

		explicit MenuScreen(const UiInputMode mode = UiInputMode::Menu)
		{
			screen->SetInputMode(mode);
			auto a{ Button().PreferredSize(Vector2f{ 100.0f, 40.0f }).SemanticName(u8"First")
				.OnClick([this] { ++clicks; }).Build() };
			auto b{ Button().PreferredSize(Vector2f{ 100.0f, 40.0f }).SemanticName(u8"Second")
				.OnClick([this] { ++clicks; }).Build() };
			first = a.get();
			second = b.get();
			screen->AddChild(VStack().Anchors(UiAnchorPreset::TopLeft).Children(std::move(a), std::move(b)).Build());
		}
	};

	TEST(UiScreenStackTest, PushActivatesAndFocuses_PopRestoresTheScreenBelowAndItsFocus)
	{
		Fixture f;
		MenuScreen main{};
		UiScreen* const mainScreen{ f.screens->Push(StringView{ UiScreenStack::kMenuLayerName }, std::move(main.screen)) };
		f.Layout();
		EXPECT_TRUE(mainScreen->IsActive());
		EXPECT_EQ(f.Focused(), main.first);	// desiredFocus 未指定 = 最初の focusable
		f.Key(Key::DownArrow);
		EXPECT_EQ(f.Focused(), main.second);

		MenuScreen options{};
		UiScreen* const optionsScreen{ f.screens->Push(StringView{ UiScreenStack::kMenuLayerName }, std::move(options.screen)) };
		f.Layout();
		EXPECT_FALSE(mainScreen->IsActive());
		EXPECT_EQ(mainScreen->GetVisibility(), UiVisibility::Collapsed);	// 同じレイヤーの下 = 非表示(状態は保つ)
		EXPECT_EQ(f.Focused(), options.first);
		EXPECT_EQ(f.screens->GetFocusScreen(), optionsScreen);

		EXPECT_TRUE(f.screens->Pop(StringView{ UiScreenStack::kMenuLayerName }));
		f.Layout();
		EXPECT_TRUE(mainScreen->IsActive());
		EXPECT_EQ(f.Focused(), main.second);	// restoreFocus = 前回位置へ戻る
	}

	TEST(UiScreenStackTest, MenuScreenBlocksLowerLayers_HudStaysVisibleButInert)
	{
		Fixture f;
		MenuScreen hud{ UiInputMode::Game };
		hud.screen->SetTakesFocus(false);	// HUD はフォーカスを取らない
		UiScreen* const hudScreen{ f.screens->Push(StringView{ UiScreenStack::kGameLayerName }, std::move(hud.screen)) };
		f.Layout();
		EXPECT_TRUE(hudScreen->IsActive());
		EXPECT_EQ(f.screens->GetFocusScreen(), nullptr);
		EXPECT_EQ(f.screens->GetEffectiveInputMode(), UiInputMode::Game);
		f.Click(Vector2f{ 10.0f, 10.0f });
		EXPECT_EQ(hud.clicks, 1);

		MenuScreen pause{};
		pause.screen->SetDesiredFocus(u8"Second");
		f.screens->Push(StringView{ UiScreenStack::kMenuLayerName }, std::move(pause.screen));
		f.Layout();
		EXPECT_FALSE(hudScreen->IsActive());
		EXPECT_EQ(hudScreen->GetVisibility(), UiVisibility::HitTestInvisible);	// 見えるがヒットしない
		EXPECT_EQ(f.screens->GetEffectiveInputMode(), UiInputMode::Menu);
		EXPECT_EQ(f.Focused(), pause.second);	// desiredFocus(semanticName)

		// ナビゲーションはフォーカス画面の中だけ(非アクティブな HUD のボタンへ抜けない)。
		for (int i{ 0 }; i < 4; ++i)
		{
			f.Key(Key::DownArrow);
			EXPECT_TRUE(f.Focused() == pause.first || f.Focused() == pause.second);
		}

		f.screens->Pop(StringView{ UiScreenStack::kMenuLayerName });
		f.Layout();
		EXPECT_TRUE(hudScreen->IsActive());
		EXPECT_EQ(f.Focused(), nullptr);	// フォーカスを取る画面が無い = スタック内のフォーカスは外れる
	}

	TEST(UiScreenStackTest, AllModeLeavesLowerLayersActive)
	{
		Fixture f;
		MenuScreen hud{ UiInputMode::Game };
		hud.screen->SetTakesFocus(false);
		UiScreen* const hudScreen{ f.screens->Push(StringView{ UiScreenStack::kGameLayerName }, std::move(hud.screen)) };
		MenuScreen map{ UiInputMode::All };
		f.screens->Push(StringView{ UiScreenStack::kGameMenuLayerName }, std::move(map.screen));
		f.Layout();
		EXPECT_TRUE(hudScreen->IsActive());
		EXPECT_EQ(f.screens->GetEffectiveInputMode(), UiInputMode::All);
		EXPECT_EQ(f.Focused(), map.first);
	}

	TEST(UiScreenStackTest, RemovingTheFocusedScreenMidStackKeepsTheOthersConsistent)
	{
		Fixture f;
		MenuScreen a{};
		MenuScreen b{};
		UiScreen* const aScreen{ f.screens->Push(StringView{ UiScreenStack::kMenuLayerName }, std::move(a.screen)) };
		UiScreen* const bScreen{ f.screens->Push(StringView{ UiScreenStack::kMenuLayerName }, std::move(b.screen)) };
		EXPECT_EQ(f.screens->GetCount(StringView{ UiScreenStack::kMenuLayerName }), 2u);
		EXPECT_TRUE(f.screens->Remove(*aScreen));	// 下の画面を直接外す
		EXPECT_EQ(f.screens->GetTop(StringView{ UiScreenStack::kMenuLayerName }), bScreen);
		EXPECT_TRUE(bScreen->IsActive());
		EXPECT_EQ(f.screens->Push(StringView{ u8"NoSuchLayer" }, std::make_unique<UiScreen>()), nullptr);
	}

	TEST(UiScreenStackTest, WrappedContentFillsTheScreenLikeALayerRootDid)
	{
		// レイヤーのルートは常に全面に配置されていた。包んでも同じ意味になる(ルート自身のアンカーは効かない)。
		Fixture f;
		auto content{ Overlay().Anchors(UiAnchorPreset::TopLeft).PreferredSize(Vector2f{ 50.0f, 50.0f }).Build() };
		UiWidget* const contentPtr{ content.get() };
		UiScreen* const screen{ f.screens->Push(StringView{ UiScreenStack::kGameLayerName }, UiScreen::Wrap(std::move(content))) };
		f.Layout();
		EXPECT_EQ(screen->GetInputMode(), UiInputMode::All);
		EXPECT_EQ(contentPtr->GetArrangedRect(), (UiRect{ 0.0f, 0.0f, 400.0f, 300.0f }));
	}

	TEST(UiScreenStackTest, ScreenPropertiesRoundTripThroughMarkup)
	{
		const StringView json{ u8R"({ "type": "UiScreen", "properties": { "_inputMode": 2, "_desiredFocus": "Play",
			"_takesFocus": false, "_backCommand": "menu.close" } })" };
		String error{};
		std::unique_ptr<UiWidget> loaded{ UiLayoutSerializer::LoadFromJson(json, &error) };
		ASSERT_NE(loaded, nullptr) << reinterpret_cast<const char*>(error.c_str());
		const UiScreen* const screen{ static_cast<const UiScreen*>(loaded.get()) };
		EXPECT_EQ(screen->GetInputMode(), UiInputMode::All);
		EXPECT_EQ(screen->GetDesiredFocus(), StringView{ u8"Play" });
		EXPECT_FALSE(screen->GetTakesFocus());
		EXPECT_EQ(screen->GetBackCommand(), StringView{ u8"menu.close" });
	}
}
