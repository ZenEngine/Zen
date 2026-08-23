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

			mainView.AddDrawPacket(DrawListTags::GBuffer, MakePacket(u8"Opaque.A", 20));
			mainView.AddDrawPacket(DrawListTags::GBuffer, MakePacket(u8"Opaque.B", 10));
			shadowView.AddDrawPacket(DrawListTags::GBuffer, MakePacket(u8"Shadow.A", 5));

			EXPECT_EQ(mainView.GetName(), StringId{ u8"mainview" });
			EXPECT_EQ(mainView.GetDrawPacketCount(DrawListTags::GBuffer), 2u);
			EXPECT_EQ(shadowView.GetDrawPacketCount(DrawListTags::GBuffer), 1u);
			EXPECT_EQ(mainView.GetDrawList(DrawListTags::GBuffer)[0].debugName, StringId{ u8"opaque.a" });
			EXPECT_EQ(shadowView.GetDrawList(DrawListTags::GBuffer)[0].debugName, StringId{ u8"shadow.a" });
		}

		TEST(RenderViewTest, StoresDrawPacketsPerTag)
		{
			RenderView view{ RenderViewDesc{ .name = StringId{ u8"TaggedView" } } };

			view.AddDrawPacket(DrawListTags::GBuffer, MakePacket(u8"Opaque", 1));
			view.AddDrawPacket(DrawListTags::ShadowDepth, MakePacket(u8"Shadow", 2));
			view.AddDrawPacket(DrawListTags::ShadowDepth, MakePacket(u8"Shadow2", 3));

			// タグ別リストは互いに独立(混ざらない)。
			EXPECT_EQ(view.GetDrawPacketCount(DrawListTags::GBuffer), 1u);
			EXPECT_EQ(view.GetDrawPacketCount(DrawListTags::ShadowDepth), 2u);
			EXPECT_FALSE(view.HasDrawPackets(DrawListTags::Velocity));
			EXPECT_EQ(view.GetDrawList(DrawListTags::GBuffer)[0].debugName, StringId{ u8"opaque" });
			EXPECT_EQ(view.GetDrawList(DrawListTags::ShadowDepth)[0].debugName, StringId{ u8"shadow" });
		}

		TEST(RenderViewTest, DrawListMaskGating)
		{
			RenderView view{};

			// 既定マスクは GBuffer のみ(probe capture 等のミニ view が明示設定なしで従来動作)。
			EXPECT_TRUE(view.NeedsDrawList(DrawListTags::GBuffer));
			EXPECT_FALSE(view.NeedsDrawList(DrawListTags::ShadowDepth));
			EXPECT_FALSE(view.NeedsDrawList(DrawListTags::Velocity));
			EXPECT_FALSE(view.NeedsDrawList(DrawListTags::Picking));
			EXPECT_FALSE(view.NeedsDrawList(DrawListTags::SelectionMask));

			DrawListMask mask{};
			mask.Set(DrawListTags::GBuffer);
			mask.Set(DrawListTags::ShadowDepth);
			mask.Set(DrawListTags::Picking);
			view.SetDrawListMask(mask);

			EXPECT_TRUE(view.NeedsDrawList(DrawListTags::GBuffer));
			EXPECT_TRUE(view.NeedsDrawList(DrawListTags::ShadowDepth));
			EXPECT_FALSE(view.NeedsDrawList(DrawListTags::Velocity));
			EXPECT_TRUE(view.NeedsDrawList(DrawListTags::Picking));
			EXPECT_FALSE(view.NeedsDrawList(DrawListTags::SelectionMask));
			EXPECT_EQ(view.GetDrawListMask().bits, mask.bits);
		}

		TEST(RenderViewTest, SortsDrawPacketsBySortKey)
		{
			RenderView view{ RenderViewDesc{ .name = StringId{ u8"SortedView" } } };

			view.AddDrawPacket(DrawListTags::GBuffer, MakePacket(u8"Late", 30));
			view.AddDrawPacket(DrawListTags::GBuffer, MakePacket(u8"Early", 10));
			view.AddDrawPacket(DrawListTags::GBuffer, MakePacket(u8"Middle", 20));
			// 別タグのリストはソート対象外(タグ単位のソート)。
			view.AddDrawPacket(DrawListTags::ShadowDepth, MakePacket(u8"ShadowLate", 99));
			view.AddDrawPacket(DrawListTags::ShadowDepth, MakePacket(u8"ShadowEarly", 1));

			view.SortDrawList(DrawListTags::GBuffer);

			const zen::Span<const DrawPacket> packets{ view.GetDrawList(DrawListTags::GBuffer) };
			ASSERT_EQ(packets.size(), 3u);
			EXPECT_EQ(packets[0].debugName, StringId{ u8"early" });
			EXPECT_EQ(packets[1].debugName, StringId{ u8"middle" });
			EXPECT_EQ(packets[2].debugName, StringId{ u8"late" });

			const zen::Span<const DrawPacket> shadowPackets{ view.GetDrawList(DrawListTags::ShadowDepth) };
			ASSERT_EQ(shadowPackets.size(), 2u);
			EXPECT_EQ(shadowPackets[0].debugName, StringId{ u8"shadowlate" }); // 未ソート=提出順のまま
		}

		TEST(RenderViewTest, ResetClearsAllLists)
		{
			RenderView view{ RenderViewDesc{ .name = StringId{ u8"PersistentView" } } };
			view.SetViewport(rhi::Viewport{ .x = 1.0f, .y = 2.0f, .width = 128.0f, .height = 64.0f });
			view.AddDrawPacket(DrawListTags::GBuffer, MakePacket(u8"Packet", 1));
			view.AddDrawPacket(DrawListTags::ShadowDepth, MakePacket(u8"Shadow", 2));
			view.AddDrawPacket(DrawListTags::SelectionMask, MakePacket(u8"Mask", 3));

			view.ResetDrawPackets();

			EXPECT_FALSE(view.HasDrawPackets(DrawListTags::GBuffer));
			EXPECT_FALSE(view.HasDrawPackets(DrawListTags::ShadowDepth));
			EXPECT_FALSE(view.HasDrawPackets(DrawListTags::SelectionMask));
			// desc/変換は保持される。
			EXPECT_EQ(view.GetName(), StringId{ u8"persistentview" });
			EXPECT_TRUE(view.GetDesc().useViewport);
			EXPECT_EQ(view.GetDesc().viewport.width, 128.0f);
		}
	}
}
