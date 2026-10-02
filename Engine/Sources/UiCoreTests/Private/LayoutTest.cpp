#include <gtest/gtest.h>

#include "FakeFontProvider.h"
#include <ZnUiCore/Widgets/UiStackPanel.h>
#include <ZnUiCore/Geometry/UiGeometry.h>
#include <ZnUiCore/Widgets/UiOverlay.h>
#include <ZnUiCore/Layout/UiLayoutTypes.h>
#include <ZnUiCore/Signals/UiState.h>
#include <ZnUiCore/Widgets/UiImage.h>

#include <ZnCore/Memory/Memory.h>
#include <ZnUiCore/Dsl/UiBuilders.h>
#include <ZnUiCore/Paint/UiDrawList.h>
#include <ZnUiCore/UiRoot.h>
#include <utility>
#include <memory>

namespace
{
	using namespace zen;
	using namespace zen::ui;

	TEST(UiLayout, StackPanelArrangesVertically)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 200.0f, 300.0f });

		auto stack{ VStack().Spacing(10.0f).Children(
			Image().PreferredSize(Vector2f{ 50.0f, 20.0f }),
			Image().PreferredSize(Vector2f{ 80.0f, 30.0f })).Build() };
		UiStackPanel* const panel{ stack.get() };
		root.SetContent(std::move(stack));
		root.UpdateLayout();

		const auto children{ panel->GetChildren() };
		ASSERT_EQ(children.size(), 2u);
		EXPECT_EQ(children[0]->GetArrangedRect(), (UiRect{ 0.0f, 0.0f, 50.0f, 20.0f }));
		EXPECT_EQ(children[1]->GetArrangedRect(), (UiRect{ 0.0f, 30.0f, 80.0f, 30.0f }));
	}

	TEST(UiLayout, StackPanelFlexGrowDistributesLeftover)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 200.0f, 300.0f });

		auto stack{ VStack().Children(
			Image().PreferredSize(Vector2f{ 50.0f, 40.0f }),
			Image().PreferredSize(Vector2f{ 50.0f, 10.0f }).Grow(1.0f)).Build() };
		UiStackPanel* const panel{ stack.get() };
		root.SetContent(std::move(stack));
		root.UpdateLayout();

		const auto children{ panel->GetChildren() };
		EXPECT_EQ(children[0]->GetArrangedRect(), (UiRect{ 0.0f, 0.0f, 50.0f, 40.0f }));
		// 余白 300-(40+10)=250 を grow=1 が総取り → 10+250=260。
		EXPECT_EQ(children[1]->GetArrangedRect(), (UiRect{ 0.0f, 40.0f, 50.0f, 260.0f }));
	}

	TEST(UiLayout, StackPanelCrossAlignment)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 200.0f, 300.0f });

		auto stack{ VStack().Children(
			Image().PreferredSize(Vector2f{ 50.0f, 10.0f }).Align(UiAlignment::Center),
			Image().PreferredSize(Vector2f{ 50.0f, 10.0f }).Align(UiAlignment::End),
			Image().PreferredSize(Vector2f{ 50.0f, 10.0f }).Align(UiAlignment::Stretch)).Build() };
		UiStackPanel* const panel{ stack.get() };
		root.SetContent(std::move(stack));
		root.UpdateLayout();

		const auto children{ panel->GetChildren() };
		EXPECT_EQ(children[0]->GetArrangedRect(), (UiRect{ 75.0f, 0.0f, 50.0f, 10.0f }));
		EXPECT_EQ(children[1]->GetArrangedRect(), (UiRect{ 150.0f, 10.0f, 50.0f, 10.0f }));
		EXPECT_EQ(children[2]->GetArrangedRect(), (UiRect{ 0.0f, 20.0f, 200.0f, 10.0f }));
	}

	TEST(UiLayout, OverlayAnchorsPresets)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 400.0f, 300.0f });

		auto overlay{ Overlay().Children(
			Image().PreferredSize(Vector2f{ 50.0f, 20.0f }).Anchors(UiAnchorPreset::TopLeft).Margin(10.0f),
			Image().PreferredSize(Vector2f{ 40.0f, 40.0f }).Anchors(UiAnchorPreset::Center),
			Image().PreferredSize(Vector2f{ 30.0f, 30.0f }).Anchors(UiAnchorPreset::BottomRight).Margin(10.0f),
			Image().Anchors(UiAnchorPreset::Fill).Margin(5.0f)).Build() };
		UiOverlay* const panel{ overlay.get() };
		root.SetContent(std::move(overlay));
		root.UpdateLayout();

		const auto children{ panel->GetChildren() };
		EXPECT_EQ(children[0]->GetArrangedRect(), (UiRect{ 10.0f, 10.0f, 50.0f, 20.0f }));
		EXPECT_EQ(children[1]->GetArrangedRect(), (UiRect{ 180.0f, 130.0f, 40.0f, 40.0f }));
		EXPECT_EQ(children[2]->GetArrangedRect(), (UiRect{ 360.0f, 260.0f, 30.0f, 30.0f }));
		EXPECT_EQ(children[3]->GetArrangedRect(), (UiRect{ 5.0f, 5.0f, 390.0f, 290.0f }));
	}

	TEST(UiLayout, TextMeasuresViaFontProvider)
	{
		UiRoot root{};
		FakeFontProvider font{};
		root.SetFontProvider(&font);
		root.SetViewportSize(Vector2f{ 200.0f, 100.0f });

		auto stack{ VStack().Children(
			Text().Content(u8"Hello").FontSize(20.0f)).Build() };
		UiStackPanel* const panel{ stack.get() };
		root.SetContent(std::move(stack));
		root.UpdateLayout();

		// 等幅フェイク: 5バイト * 20*0.5 = 50 幅、高さ 20。
		EXPECT_EQ(panel->GetChildren()[0]->GetArrangedRect(), (UiRect{ 0.0f, 0.0f, 50.0f, 20.0f }));
	}

	/** MeasureContent の呼び出し回数を数える計測用ウィジェット。 */
	class CountingWidget final : public UiWidget
	{
	public:
		int measureCount{ 0 };

	protected:
		[[nodiscard]] Vector2f MeasureContent(const UiConstraints& /*constraints*/) override
		{
			++measureCount;
			return Vector2f{ 10.0f, 10.0f };
		}
	};

	TEST(UiLayout, CleanSiblingSkipsMeasure)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 200.0f, 300.0f });

		auto first{ std::make_unique<CountingWidget>() };
		auto second{ std::make_unique<CountingWidget>() };
		CountingWidget* const firstPtr{ first.get() };
		CountingWidget* const secondPtr{ second.get() };

		auto stack{ VStack().Children(std::move(first), std::move(second)).Build() };
		root.SetContent(std::move(stack));
		root.UpdateLayout();
		EXPECT_EQ(firstPtr->measureCount, 1);
		EXPECT_EQ(secondPtr->measureCount, 1);

		// 片方だけ無効化 → clean な兄弟は MeasureContent が呼ばれない(キャッシュ返し)。
		firstPtr->SetPreferredSize(Vector2f{ 20.0f, 20.0f });
		root.UpdateLayout();
		EXPECT_EQ(firstPtr->measureCount, 2);
		EXPECT_EQ(secondPtr->measureCount, 1);
		EXPECT_EQ(firstPtr->GetArrangedRect(), (UiRect{ 0.0f, 0.0f, 20.0f, 20.0f }));
		EXPECT_EQ(secondPtr->GetArrangedRect(), (UiRect{ 0.0f, 20.0f, 10.0f, 10.0f }));
	}

	TEST(UiLayout, ShowCollapsesAndMountsByBinding)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 200.0f, 300.0f });
		UiState<bool> visible{ false };

		auto inner{ Image().PreferredSize(Vector2f{ 50.0f, 50.0f }).Build() };
		UiImage* const innerPtr{ inner.get() };

		auto stack{ VStack().Children(
			Show([&] { return visible.Get(); }).Children(std::move(inner)),
			Image().PreferredSize(Vector2f{ 30.0f, 30.0f })).Build() };
		UiStackPanel* const panel{ stack.get() };
		root.SetContent(std::move(stack));
		root.UpdateLayout();

		// 非表示: ゼロサイズ(collapsed)で、子はマウントされていない。
		EXPECT_FALSE(innerPtr->IsMounted());
		EXPECT_EQ(panel->GetChildren()[1]->GetArrangedRect(), (UiRect{ 0.0f, 0.0f, 30.0f, 30.0f }));

		visible.Set(true);
		root.GetScheduler().Flush();
		root.UpdateLayout();
		EXPECT_TRUE(innerPtr->IsMounted());
		EXPECT_EQ(innerPtr->GetArrangedRect(), (UiRect{ 0.0f, 0.0f, 50.0f, 50.0f }));
		EXPECT_EQ(panel->GetChildren()[1]->GetArrangedRect(), (UiRect{ 0.0f, 50.0f, 30.0f, 30.0f }));

		visible.Set(false);
		root.GetScheduler().Flush();
		root.UpdateLayout();
		EXPECT_FALSE(innerPtr->IsMounted());
		EXPECT_EQ(panel->GetChildren()[1]->GetArrangedRect(), (UiRect{ 0.0f, 0.0f, 30.0f, 30.0f }));
	}

	TEST(UiLayout, TextReshapesWhenGlyphCacheVersionChanges)
	{
		UiRoot root{};
		FakeFontProvider font{};
		root.SetFontProvider(&font);
		root.SetViewportSize(Vector2f{ 200.0f, 100.0f });
		root.SetContent(VStack().Children(Text().Content(u8"Hello").FontSize(20.0f)).Build());
		root.UpdateLayout();

		UiDrawList drawList{};
		EXPECT_TRUE(root.PaintIfNeeded(drawList));
		EXPECT_EQ(font.shapeCount, 1);

		// 世代が同じなら再描画でも整形キャッシュを使う。
		root.RequestRepaint();
		EXPECT_TRUE(root.PaintIfNeeded(drawList));
		EXPECT_EQ(font.shapeCount, 1);

		// 世代が進んだ(アトラス再パック相当)= UV が無効 → 再整形される。
		++font.version;
		root.RequestRepaint();
		EXPECT_TRUE(root.PaintIfNeeded(drawList));
		EXPECT_EQ(font.shapeCount, 2);
	}

	TEST(UiLayout, SteadyLayoutIsAllocationFree)
	{
		UiRoot root{};
		FakeFontProvider font{};
		root.SetFontProvider(&font);
		root.SetViewportSize(Vector2f{ 400.0f, 300.0f });

		root.SetContent(Overlay().Children(
			VStack().Anchors(UiAnchorPreset::TopLeft).Margin(24.0f).Spacing(8.0f).Children(
				Text().Content(u8"HP 100").FontSize(28.0f),
				Image().PreferredSize(Vector2f{ 320.0f, 18.0f }))).Build());
		root.UpdateLayout();

		// 定常フレーム: dirty なし → UpdateLayout は空判定のみでゼロアロケ。
		const Memory::Snapshot before{ Memory::CaptureSnapshot() };
		for (int i{ 0 }; i < 100; ++i)
		{
			root.GetScheduler().Flush();
			root.UpdateLayout();
		}
		const Memory::Snapshot after{ Memory::CaptureSnapshot() };
		EXPECT_EQ(after.totalAllocations, before.totalAllocations); // 累積の確保回数(確保 + 即解放も見逃さない)
	}
}
