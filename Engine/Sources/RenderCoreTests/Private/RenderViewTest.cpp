#include <ZnRenderCore/RenderView.h>
#include <ZnCore/Containers/Span.h>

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

			mainView.AddDrawPacket(MakePacket(u8"Opaque.A", 20));
			mainView.AddDrawPacket(MakePacket(u8"Opaque.B", 10));
			shadowView.AddDrawPacket(MakePacket(u8"Shadow.A", 5));

			EXPECT_EQ(mainView.GetName(), StringId{ u8"mainview" });
			EXPECT_EQ(mainView.GetDrawPacketCount(), 2u);
			EXPECT_EQ(shadowView.GetDrawPacketCount(), 1u);
			EXPECT_EQ(mainView.GetDrawPackets()[0].debugName, StringId{ u8"opaque.a" });
			EXPECT_EQ(shadowView.GetDrawPackets()[0].debugName, StringId{ u8"shadow.a" });
		}

		TEST(RenderViewTest, SortsDrawPacketsBySortKey)
		{
			RenderView view{ RenderViewDesc{ .name = StringId{ u8"SortedView" } } };

			view.AddDrawPacket(MakePacket(u8"Late", 30));
			view.AddDrawPacket(MakePacket(u8"Early", 10));
			view.AddDrawPacket(MakePacket(u8"Middle", 20));

			view.SortDrawPackets();

			const zen::Span<const DrawPacket> packets{ view.GetDrawPackets() };
			ASSERT_EQ(packets.size(), 3u);
			EXPECT_EQ(packets[0].debugName, StringId{ u8"early" });
			EXPECT_EQ(packets[1].debugName, StringId{ u8"middle" });
			EXPECT_EQ(packets[2].debugName, StringId{ u8"late" });
		}

		TEST(RenderViewTest, ResetKeepsViewDescription)
		{
			RenderView view{ RenderViewDesc{ .name = StringId{ u8"PersistentView" } } };
			view.SetViewport(rhi::Viewport{ .x = 1.0f, .y = 2.0f, .width = 128.0f, .height = 64.0f });
			view.AddDrawPacket(MakePacket(u8"Packet", 1));

			view.ResetDrawPackets();

			EXPECT_FALSE(view.HasDrawPackets());
			EXPECT_EQ(view.GetName(), StringId{ u8"persistentview" });
			EXPECT_TRUE(view.GetDesc().useViewport);
			EXPECT_EQ(view.GetDesc().viewport.width, 128.0f);
		}
	}
}
