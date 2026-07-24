#include <ZnRenderCore/DrawPacket.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnRenderCore/DrawList.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnCore/Containers/Span.h>

#include <cstdint>
#include <gtest/gtest.h>

namespace zen::test
{
	namespace
	{
		[[nodiscard]] DrawPacket MakePacket(const char8_t* name, uint64_t sortKey)
		{
			return DrawPacket::CreateDraw(
				StringId{ name },
				rhi::PipelineHandle{},
				3,
				sortKey);
		}

		TEST(RenderViewTest, StoresDrawPacketsPerView)
		{
			RenderView mainView{ RenderViewDesc{ .name = StringId{ u8"MainView" } } };
			RenderView shadowView{ RenderViewDesc{ .name = StringId{ u8"ShadowView" } } };

			mainView.AddDrawPacket(DrawListTag::GBuffer, MakePacket(u8"Opaque.A", 20));
			mainView.AddDrawPacket(DrawListTag::GBuffer, MakePacket(u8"Opaque.B", 10));
			shadowView.AddDrawPacket(DrawListTag::GBuffer, MakePacket(u8"Shadow.A", 5));

			EXPECT_EQ(mainView.GetName(), StringId{ u8"mainview" });
			EXPECT_EQ(mainView.GetDrawPacketCount(DrawListTag::GBuffer), 2u);
			EXPECT_EQ(shadowView.GetDrawPacketCount(DrawListTag::GBuffer), 1u);
			EXPECT_EQ(mainView.GetDrawList(DrawListTag::GBuffer)[0].debugName, StringId{ u8"opaque.a" });
			EXPECT_EQ(shadowView.GetDrawList(DrawListTag::GBuffer)[0].debugName, StringId{ u8"shadow.a" });
		}

		TEST(RenderViewTest, StoresDrawPacketsPerTag)
		{
			RenderView view{ RenderViewDesc{ .name = StringId{ u8"TaggedView" } } };

			view.AddDrawPacket(DrawListTag::GBuffer, MakePacket(u8"Opaque", 1));
			view.AddDrawPacket(DrawListTag::ShadowDepth, MakePacket(u8"Shadow", 2));
			view.AddDrawPacket(DrawListTag::ShadowDepth, MakePacket(u8"Shadow2", 3));

			// タグ別リストは互いに独立(混ざらない)。
			EXPECT_EQ(view.GetDrawPacketCount(DrawListTag::GBuffer), 1u);
			EXPECT_EQ(view.GetDrawPacketCount(DrawListTag::ShadowDepth), 2u);
			EXPECT_FALSE(view.HasDrawPackets(DrawListTag::Velocity));
			EXPECT_EQ(view.GetDrawList(DrawListTag::GBuffer)[0].debugName, StringId{ u8"opaque" });
			EXPECT_EQ(view.GetDrawList(DrawListTag::ShadowDepth)[0].debugName, StringId{ u8"shadow" });
		}

		TEST(RenderViewTest, DrawListMaskGating)
		{
			RenderView view{};

			// 既定マスクは GBuffer のみ(probe capture 等のミニ view が明示設定なしで従来動作)。
			EXPECT_TRUE(view.NeedsDrawList(DrawListTag::GBuffer));
			EXPECT_FALSE(view.NeedsDrawList(DrawListTag::ShadowDepth));
			EXPECT_FALSE(view.NeedsDrawList(DrawListTag::Velocity));
			EXPECT_FALSE(view.NeedsDrawList(DrawListTag::Picking));
			EXPECT_FALSE(view.NeedsDrawList(DrawListTag::SelectionMask));

			DrawListMask mask{};
			mask.Set(DrawListTag::GBuffer);
			mask.Set(DrawListTag::ShadowDepth);
			mask.Set(DrawListTag::Picking);
			view.SetDrawListMask(mask);

			EXPECT_TRUE(view.NeedsDrawList(DrawListTag::GBuffer));
			EXPECT_TRUE(view.NeedsDrawList(DrawListTag::ShadowDepth));
			EXPECT_FALSE(view.NeedsDrawList(DrawListTag::Velocity));
			EXPECT_TRUE(view.NeedsDrawList(DrawListTag::Picking));
			EXPECT_FALSE(view.NeedsDrawList(DrawListTag::SelectionMask));
			EXPECT_EQ(view.GetDrawListMask().bits, mask.bits);
		}

		TEST(RenderViewTest, SortsDrawPacketsBySortKey)
		{
			RenderView view{ RenderViewDesc{ .name = StringId{ u8"SortedView" } } };

			view.AddDrawPacket(DrawListTag::GBuffer, MakePacket(u8"Late", 30));
			view.AddDrawPacket(DrawListTag::GBuffer, MakePacket(u8"Early", 10));
			view.AddDrawPacket(DrawListTag::GBuffer, MakePacket(u8"Middle", 20));
			// 別タグのリストはソート対象外(タグ単位のソート)。
			view.AddDrawPacket(DrawListTag::ShadowDepth, MakePacket(u8"ShadowLate", 99));
			view.AddDrawPacket(DrawListTag::ShadowDepth, MakePacket(u8"ShadowEarly", 1));

			view.SortDrawList(DrawListTag::GBuffer);

			const zen::Span<const DrawPacket> packets{ view.GetDrawList(DrawListTag::GBuffer) };
			ASSERT_EQ(packets.size(), 3u);
			EXPECT_EQ(packets[0].debugName, StringId{ u8"early" });
			EXPECT_EQ(packets[1].debugName, StringId{ u8"middle" });
			EXPECT_EQ(packets[2].debugName, StringId{ u8"late" });

			const zen::Span<const DrawPacket> shadowPackets{ view.GetDrawList(DrawListTag::ShadowDepth) };
			ASSERT_EQ(shadowPackets.size(), 2u);
			EXPECT_EQ(shadowPackets[0].debugName, StringId{ u8"shadowlate" }); // 未ソート=提出順のまま
		}

		TEST(RenderViewTest, ResetClearsAllLists)
		{
			RenderView view{ RenderViewDesc{ .name = StringId{ u8"PersistentView" } } };
			view.SetViewport(rhi::Viewport{ .x = 1.0f, .y = 2.0f, .width = 128.0f, .height = 64.0f });
			view.AddDrawPacket(DrawListTag::GBuffer, MakePacket(u8"Packet", 1));
			view.AddDrawPacket(DrawListTag::ShadowDepth, MakePacket(u8"Shadow", 2));
			view.AddDrawPacket(DrawListTag::SelectionMask, MakePacket(u8"Mask", 3));

			view.ResetDrawPackets();

			EXPECT_FALSE(view.HasDrawPackets(DrawListTag::GBuffer));
			EXPECT_FALSE(view.HasDrawPackets(DrawListTag::ShadowDepth));
			EXPECT_FALSE(view.HasDrawPackets(DrawListTag::SelectionMask));
			// desc/変換は保持される。
			EXPECT_EQ(view.GetName(), StringId{ u8"persistentview" });
			EXPECT_TRUE(view.GetDesc().useViewport);
			EXPECT_EQ(view.GetDesc().viewport.width, 128.0f);
		}
	}
}
