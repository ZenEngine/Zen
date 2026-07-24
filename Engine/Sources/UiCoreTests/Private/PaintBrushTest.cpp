#include <ZnUiCore/Widgets/UiImage.h>
#include <ZnUiCore/Animation/UiEasing.h>
#include <ZnUiCore/Widgets/UiButton.h>
#include <ZnUiCore/Geometry/UiGeometry.h>
#include <ZnUiCore/Widgets/UiScrollBox.h>
#include <cstddef>
#include <gtest/gtest.h>

#include <ZnUiCore/Dsl/UiBuilders.h>
#include <ZnUiCore/Input/UiHitTest.h>
#include <ZnUiCore/Paint/UiDrawList.h>
#include <ZnUiCore/UiRoot.h>

#include <ZnCore/Math/MathUtility.h>
#include <cmath>
#include <utility>

namespace
{
	using namespace zen;
	using namespace zen::ui;

	TEST(UiTransformTest, PivotRotationAndScale)
	{
		// 中心 (10,10) で 90° 回転: (10,0) → (20,10)。
		const UiTransform2D rotate{ UiTransform2D::FromPivot(
			Vector2f{ 10.0f, 10.0f }, Math::Pi * 0.5f, Vector2f{ 1.0f, 1.0f }) };
		const Vector2f rotated{ rotate.Apply(Vector2f{ 10.0f, 0.0f }) };
		EXPECT_NEAR(rotated.GetX(), 20.0f, 0.001f);
		EXPECT_NEAR(rotated.GetY(), 10.0f, 0.001f);

		// 中心 (10,10) で 2倍: (10,0) → (10,-10)。
		const UiTransform2D scale{ UiTransform2D::FromPivot(
			Vector2f{ 10.0f, 10.0f }, 0.0f, Vector2f{ 2.0f, 2.0f }) };
		const Vector2f scaled{ scale.Apply(Vector2f{ 10.0f, 0.0f }) };
		EXPECT_NEAR(scaled.GetX(), 10.0f, 0.001f);
		EXPECT_NEAR(scaled.GetY(), -10.0f, 0.001f);
	}

	TEST(UiTransformTest, RenderTransformMovesVerticesNotLayout)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 200.0f, 200.0f });

		auto image{ Image().PreferredSize(Vector2f{ 100.0f, 100.0f }).Build() };
		UiImage* const imagePtr{ image.get() };
		root.SetContent(Overlay().Children(std::move(image)).Build());
		root.UpdateLayout();

		UiDrawList drawList{};
		ASSERT_TRUE(root.PaintIfNeeded(drawList));
		ASSERT_EQ(drawList.Vertices().size(), 4u);
		EXPECT_EQ(drawList.Vertices()[0].position, (Vector2f{ 0.0f, 0.0f }));

		// 2倍スケール(中心 pivot): 頂点は (-50,-50)〜(150,150) へ広がるが、レイアウトは不変。
		imagePtr->SetRenderScale(Vector2f{ 2.0f, 2.0f });
		root.UpdateLayout();
		ASSERT_TRUE(root.PaintIfNeeded(drawList));
		ASSERT_EQ(drawList.Vertices().size(), 4u);
		EXPECT_NEAR(drawList.Vertices()[0].position.GetX(), -50.0f, 0.001f);
		EXPECT_NEAR(drawList.Vertices()[2].position.GetX(), 150.0f, 0.001f);
		// arranged rect(=レイアウトとヒットテストの真実)は動かない。
		EXPECT_EQ(imagePtr->GetArrangedRect(), (UiRect{ 0.0f, 0.0f, 100.0f, 100.0f }));
		EXPECT_EQ(UiHitTest::Query(*root.GetContent(), Vector2f{ 120.0f, 120.0f }), nullptr);
	}

	TEST(UiTransformTest, TransitionsAnimateRenderScale)
	{
		UiRoot root{};
		root.SetViewportSize(Vector2f{ 200.0f, 200.0f });

		auto button{ Button().PreferredSize(Vector2f{ 100.0f, 40.0f })
			.Transition(UiWidget::kRenderScaleProperty, 0.2f, UiEasing::Linear).Build() };
		UiButton* const buttonPtr{ button.get() };
		root.SetContent(Overlay().Children(std::move(button)).Build());
		root.UpdateLayout();

		// バウンス: 1.0 → 1.2 の中断可能遷移。
		buttonPtr->SetRenderScale(Vector2f{ 1.2f, 1.2f });
		EXPECT_EQ(buttonPtr->GetRenderScale(), (Vector2f{ 1.0f, 1.0f }));	// 開始スナップショット
		root.TickAnimations(0.1f);
		EXPECT_NEAR(buttonPtr->GetRenderScale().GetX(), 1.1f, 0.001f);
		root.TickAnimations(0.1f);
		EXPECT_NEAR(buttonPtr->GetRenderScale().GetX(), 1.2f, 0.001f);
	}

	/**
	* 罠: 拡大演出(レンダートランスフォーム)は親のクリップ矩形で切られる(Slate 同様)。
	* クリップ容器の端に接した要素は膨らんだ側が見切れるので、演出する要素は容器より小さくし
	* 交差軸を Center にして左右に余白を残すこと。
	*/
	TEST(UiTransformTest, RenderScaleIsClippedByAncestorClipContainer)
	{
		const auto scaledBoundsInsideClip{ [](const UiAlignment alignment)
		{
			UiRoot root{};
			root.SetViewportSize(Vector2f{ 400.0f, 400.0f });

			// クリップ容器(ScrollBox)340 幅に 280 幅のボタン。
			auto button{ Button().PreferredSize(Vector2f{ 280.0f, 48.0f }).Align(alignment).Build() };
			UiButton* const buttonPtr{ button.get() };
			auto box{ ScrollBox().PreferredSize(Vector2f{ 340.0f, 200.0f })
				.Children(VStack().Children(std::move(button))).Build() };
			UiScrollBox* const boxPtr{ box.get() };
			root.SetContent(Overlay().Children(std::move(box)).Build());
			root.UpdateLayout();

			buttonPtr->SetRenderScale(Vector2f{ 1.06f, 1.06f });	// ホバー相当(中心 pivot)

			UiDrawList drawList{};
			root.PaintIfNeeded(drawList);

			// ボタン背景クアッドの変換後の左端が、クリップ(容器)の左端より内側か。
			const UiRect& rect{ buttonPtr->GetArrangedRect() };
			const UiTransform2D transform{ buttonPtr->GetRenderTransform() };
			const float scaledLeft{ transform.Apply(Vector2f{ rect.Left(), rect.Top() }).GetX() };
			return scaledLeft >= boxPtr->GetArrangedRect().Left();
		} };

		// Start 揃え(容器の端に接する): 膨らんだ左側がクリップからはみ出す=見切れる。
		EXPECT_FALSE(scaledBoundsInsideClip(UiAlignment::Start));
		// Center 揃え(左右に余白): 収まる。
		EXPECT_TRUE(scaledBoundsInsideClip(UiAlignment::Center));
	}

	TEST(UiBrushTest, RoundedBoxIsSingleSdfQuad)
	{
		UiDrawList drawList{};
		drawList.Reset(UiRect{ 0.0f, 0.0f, 200.0f, 200.0f });
		drawList.AddRoundedRect(UiRect{ 20.0f, 20.0f, 100.0f, 60.0f }, 12.0f, 0xFF3366FFu);

		// CPU テッセレーション無し: 常に 1 クアッド(4頂点)。AA と角丸は PS の距離場が出す。
		EXPECT_EQ(drawList.Vertices().size(), 4u);
		ASSERT_EQ(drawList.Shapes().size(), 1u);

		const UiShapeParams& shape{ drawList.Shapes()[0] };
		EXPECT_EQ(shape.halfSize, (Vector2f{ 50.0f, 30.0f }));
		EXPECT_FLOAT_EQ(shape.cornerRadii[0], 12.0f);
		EXPECT_FLOAT_EQ(shape.cornerRadii[2], 12.0f);

		// 頂点は形状を参照し、uv には形状ローカル座標(中心原点)が入る。
		EXPECT_EQ(drawList.Vertices()[0].shapeIndex, 0u);
		EXPECT_LT(drawList.Vertices()[0].uv.GetX(), 0.0f);	// 左上=負
		EXPECT_GT(drawList.Vertices()[2].uv.GetX(), 0.0f);	// 右下=正
	}

	TEST(UiBrushTest, RadiusIsClampedToHalfExtent)
	{
		UiDrawList drawList{};
		drawList.Reset(UiRect{ 0.0f, 0.0f, 200.0f, 200.0f });
		// 半径 999 は短辺の半分(20)でクランプ=カプセル形状(潰れない)。
		drawList.AddRoundedRect(UiRect{ 0.0f, 0.0f, 100.0f, 40.0f }, 999.0f, 0xFFFFFFFFu);

		ASSERT_EQ(drawList.Shapes().size(), 1u);
		EXPECT_FLOAT_EQ(drawList.Shapes()[0].cornerRadii[0], 20.0f);
	}

	TEST(UiBrushTest, ShadowExpandsQuadButNotShape)
	{
		UiDrawList drawList{};
		drawList.Reset(UiRect{ 0.0f, 0.0f, 400.0f, 400.0f });

		UiBoxEffects effects{};
		effects.shadowSize = 16.0f;
		effects.shadowOffset = Vector2f{ 0.0f, 4.0f };
		effects.shadowColor = 0x80000000u;
		drawList.AddRoundedBox(UiRect{ 100.0f, 100.0f, 100.0f, 50.0f }, UiCornerRadii{ 8.0f }, 0xFFFFFFFFu, effects);

		ASSERT_EQ(drawList.Vertices().size(), 4u);
		ASSERT_EQ(drawList.Shapes().size(), 1u);

		// クアッドはシャドウを覆うぶん広がる(距離場は形状の外まで評価される)。
		EXPECT_LT(drawList.Vertices()[0].position.GetX(), 100.0f);
		EXPECT_GT(drawList.Vertices()[2].position.GetY(), 150.0f);
		// 形状自体(halfSize)は元の矩形のまま=見た目の大きさは変わらない。
		EXPECT_EQ(drawList.Shapes()[0].halfSize, (Vector2f{ 50.0f, 25.0f }));
		EXPECT_FLOAT_EQ(drawList.Shapes()[0].shadowSize, 16.0f);
	}

	TEST(UiBrushTest, BorderIsSdfBoxWithoutFill)
	{
		UiDrawList drawList{};
		drawList.Reset(UiRect{ 0.0f, 0.0f, 200.0f, 200.0f });
		drawList.AddBorder(UiRect{ 10.0f, 10.0f, 80.0f, 40.0f }, 2.0f, 0xFFFFFFFFu, UiCornerRadii{ 6.0f });

		ASSERT_EQ(drawList.Shapes().size(), 1u);
		EXPECT_FLOAT_EQ(drawList.Shapes()[0].borderThickness, 2.0f);
		EXPECT_EQ(drawList.Vertices()[0].color, 0x00000000u);	// 塗りは透明(枠線のみ)
		EXPECT_EQ(drawList.Vertices().size(), 4u);				// 4本の矩形ではなく1クアッド
	}

	TEST(UiBrushTest, GradientHasPerCornerColors)
	{
		UiDrawList drawList{};
		drawList.Reset(UiRect{ 0.0f, 0.0f, 100.0f, 100.0f });
		drawList.AddGradientRect(UiRect{ 0.0f, 0.0f, 50.0f, 50.0f },
			UiGradient{ 0xFF000000u, 0xFFFFFFFFu, /*vertical*/ true });

		ASSERT_EQ(drawList.Vertices().size(), 4u);
		// 上2頂点=start、下2頂点=end(縦グラデーション)。
		EXPECT_EQ(drawList.Vertices()[0].color, 0xFF000000u);
		EXPECT_EQ(drawList.Vertices()[1].color, 0xFF000000u);
		EXPECT_EQ(drawList.Vertices()[2].color, 0xFFFFFFFFu);
		EXPECT_EQ(drawList.Vertices()[3].color, 0xFFFFFFFFu);
	}

	TEST(UiBrushTest, NineSliceEmitsNineCellsWithFixedCorners)
	{
		UiDrawList drawList{};
		drawList.Reset(UiRect{ 0.0f, 0.0f, 500.0f, 500.0f });
		// 64x64 のテクスチャ、16px 分割。描画先は 200x100。
		drawList.AddNineSlice(
			UiRect{ 0.0f, 0.0f, 200.0f, 100.0f }, /*texture*/ 5u, Vector2f{ 64.0f, 64.0f },
			UiMargin{ 16.0f }, 0xFFFFFFFFu);

		ASSERT_EQ(drawList.Vertices().size(), 9u * 4u);	// 9セル
		const Span<const UiVertex> vertices{ drawList.Vertices() };

		// 左上セル: 画面 16x16(原寸)・UV (0,0)-(0.25,0.25)。
		EXPECT_EQ(vertices[0].position, (Vector2f{ 0.0f, 0.0f }));
		EXPECT_EQ(vertices[2].position, (Vector2f{ 16.0f, 16.0f }));
		EXPECT_NEAR(vertices[2].uv.GetX(), 0.25f, 0.001f);
		EXPECT_NEAR(vertices[2].uv.GetY(), 0.25f, 0.001f);

		// 中央セル(index 4): 画面 (16,16)-(184,84) = 辺と中央だけが伸びている。
		const std::size_t center{ 4u * 4u };
		EXPECT_EQ(vertices[center].position, (Vector2f{ 16.0f, 16.0f }));
		EXPECT_EQ(vertices[center + 2].position, (Vector2f{ 184.0f, 84.0f }));

		// 右下セル(index 8): 画面 (184,84)-(200,100)(原寸 16x16)。
		const std::size_t bottomRight{ 8u * 4u };
		EXPECT_EQ(vertices[bottomRight].position, (Vector2f{ 184.0f, 84.0f }));
		EXPECT_EQ(vertices[bottomRight + 2].position, (Vector2f{ 200.0f, 100.0f }));
	}

	TEST(UiBrushTest, LineIsRotatedQuad)
	{
		UiDrawList drawList{};
		drawList.Reset(UiRect{ 0.0f, 0.0f, 100.0f, 100.0f });
		// 水平線(太さ 4): (10,50)→(90,50)。
		drawList.AddLine(Vector2f{ 10.0f, 50.0f }, Vector2f{ 90.0f, 50.0f }, 4.0f, 0xFF00FF00u);

		ASSERT_EQ(drawList.Vertices().size(), 4u);
		EXPECT_NEAR(drawList.Vertices()[0].position.GetX(), 10.0f, 0.001f);
		EXPECT_NEAR(drawList.Vertices()[0].position.GetY(), 48.0f, 0.001f);
		EXPECT_NEAR(drawList.Vertices()[2].position.GetX(), 90.0f, 0.001f);
		EXPECT_NEAR(drawList.Vertices()[2].position.GetY(), 52.0f, 0.001f);
	}
}
