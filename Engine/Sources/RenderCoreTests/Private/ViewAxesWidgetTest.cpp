#include <ZnRenderCore/ViewAxesWidget.h>
#include <ZnCore/Math/Vector3.h>

#include <cstdint>
#include <gtest/gtest.h>

namespace zen::test
{
	namespace
	{
		// 恒等ビュー(カメラがワールド軸そのまま): +X=右 / +Y=上 / +Z=視点側(右手系 -Z 前方)。
		constexpr float kWidth{ 1280.0f };
		constexpr float kHeight{ 720.0f };

		[[nodiscard]] ViewAxesLayout MakeIdentityLayout()
		{
			const Vector3f axisInView[3]{
				Vector3f{ 1.0f, 0.0f, 0.0f },
				Vector3f{ 0.0f, 1.0f, 0.0f },
				Vector3f{ 0.0f, 0.0f, 1.0f },
			};
			return ComputeViewAxesLayout(axisInView, kWidth, kHeight);
		}

		TEST(ViewAxesWidgetTest, IdentityViewPlacesAxesAroundTopRightCenter)
		{
			const ViewAxesLayout layout{ MakeIdentityLayout() };
			ASSERT_TRUE(layout.valid);
			EXPECT_FLOAT_EQ(layout.centerX, kWidth - kViewAxesMarginPx - kViewAxesOuterRadiusPx);
			EXPECT_FLOAT_EQ(layout.centerY, kViewAxesMarginPx + kViewAxesOuterRadiusPx);
			// Z はカメラと一直線(|z|>0.9999)= 手前側 1 個へ縮退、X/Y は ± の 2 個 → 計 5 個。
			EXPECT_EQ(layout.circleCount, 5u);
			// +X(axis=0)は中心の右、+Y(axis=1)は中心の上(スクリーン y は下向き)。
			for (uint32_t i{ 0 }; i < layout.circleCount; ++i)
			{
				const ViewAxesLayout::Circle& circle{ layout.circles[i] };
				if (circle.axis == 0) { EXPECT_GT(circle.x, layout.centerX); }
				if (circle.axis == 1) { EXPECT_LT(circle.y, layout.centerY); }
			}
		}

		TEST(ViewAxesWidgetTest, HitTestPicksCircleWidgetAndOutside)
		{
			const ViewAxesLayout layout{ MakeIdentityLayout() };
			ASSERT_TRUE(layout.valid);
			// +X 円の中心 = axis 0 のヒット。
			for (uint32_t i{ 0 }; i < layout.circleCount; ++i)
			{
				if (layout.circles[i].axis == 0)
				{
					EXPECT_EQ(HitTestViewAxes(layout, layout.circles[i].x, layout.circles[i].y), 0);
				}
			}
			// ウィジェット中心 = 円上ではない(恒等ビューの Z 縮退円が中心にあるため axis 2)。
			// 中心から円半径より外+ウィジェット内の点 = kViewAxesHitWidget。
			const float betweenX{ layout.centerX + kViewAxesCircleRadiusPx * 2.0f };
			EXPECT_EQ(HitTestViewAxes(layout, betweenX, layout.centerY + kViewAxesCircleRadiusPx * 2.0f),
				kViewAxesHitWidget);
			// ビューポート左上 = ウィジェット外。
			EXPECT_EQ(HitTestViewAxes(layout, 10.0f, 10.0f), kViewAxesHitNone);
		}

		TEST(ViewAxesWidgetTest, TinyViewportIsInvalidAndUnhittable)
		{
			const Vector3f axisInView[3]{
				Vector3f{ 1.0f, 0.0f, 0.0f },
				Vector3f{ 0.0f, 1.0f, 0.0f },
				Vector3f{ 0.0f, 0.0f, 1.0f },
			};
			const ViewAxesLayout layout{ ComputeViewAxesLayout(axisInView, 64.0f, 64.0f) };
			EXPECT_FALSE(layout.valid);
			EXPECT_EQ(HitTestViewAxes(layout, 32.0f, 32.0f), kViewAxesHitNone);
		}

		TEST(ViewAxesWidgetTest, HoverStoreRoundTripsPerView)
		{
			SetViewAxesHover(101, 3);
			SetViewAxesHover(202, kViewAxesHitWidget);
			EXPECT_EQ(GetViewAxesHover(101), 3);
			EXPECT_EQ(GetViewAxesHover(202), kViewAxesHitWidget);
			EXPECT_EQ(GetViewAxesHover(999), kViewAxesHitNone); // 未登録 view はホバー無し
			SetViewAxesHover(101, kViewAxesHitNone);
			EXPECT_EQ(GetViewAxesHover(101), kViewAxesHitNone);
		}
	}
}
