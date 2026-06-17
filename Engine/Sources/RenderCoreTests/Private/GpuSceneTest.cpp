#include <ZnRenderCore/GpuScene.h>
#include <ZnCore/Containers/Span.h>

#include <gtest/gtest.h>

namespace zen::test
{
	namespace
	{
		[[nodiscard]] rhi::BufferHandle Buffer(uint32_t index)
		{
			return rhi::BufferHandle{ .index = index, .generation = 1 };
		}

		[[nodiscard]] rhi::TextureHandle Texture(uint32_t index)
		{
			return rhi::TextureHandle{ .index = index, .generation = 1 };
		}

		[[nodiscard]] GpuDrawBatch MakeBatch(const char8_t* name, uint64_t sortKey)
		{
			return GpuDrawBatch::CreateIndexedIndirect(
				StringId{ name },
				rhi::PipelineHandle{},
				Buffer(10),
				0,
				128,
				Buffer(11),
				0,
				sortKey);
		}

		TEST(GpuSceneTest, StoresSceneResources)
		{
			GpuScene scene{};
			scene.SetResources(GpuSceneResources{
				.instanceDataBuffer = Buffer(1),
				.meshletDataBuffer = Buffer(2),
				.materialDataBuffer = Buffer(3),
				.transformDataBuffer = Buffer(4),
				.maxInstances = 100,
				.maxMeshlets = 200,
				.maxMaterials = 300,
			});

			EXPECT_EQ(scene.GetResources().instanceDataBuffer, Buffer(1));
			EXPECT_EQ(scene.GetResources().meshletDataBuffer, Buffer(2));
			EXPECT_EQ(scene.GetResources().maxInstances, 100u);
			EXPECT_EQ(scene.GetResources().maxMeshlets, 200u);
			EXPECT_EQ(scene.GetResources().maxMaterials, 300u);
		}

		TEST(GpuSceneTest, StoresViewsAndFindsByCaseInsensitiveName)
		{
			GpuScene scene{};
			const GpuSceneViewHandle mainViewHandle{
				scene.AddView(GpuSceneViewDesc{ .name = StringId{ u8"MainView" } }) };
			const GpuSceneViewHandle shadowViewHandle{
				scene.AddView(GpuSceneViewDesc{ .name = StringId{ u8"ShadowView" } }) };
			GpuSceneView& mainView{ scene.GetView(mainViewHandle) };
			GpuSceneView& shadowView{ scene.GetView(shadowViewHandle) };

			mainView.SetResources(GpuSceneViewResources{
				.visibleInstanceBuffer = Buffer(20),
				.drawCommandBuffer = Buffer(21),
				.drawCountBuffer = Buffer(22),
				.materialBinBuffer = Buffer(23),
				.visibilityBuffer = Texture(24),
				.maxVisibleInstances = 4096,
				.maxDrawCommands = 1024,
			});
			shadowView.SetResources(GpuSceneViewResources{
				.visibleInstanceBuffer = Buffer(30),
				.drawCommandBuffer = Buffer(31),
				.drawCountBuffer = Buffer(32),
				.maxVisibleInstances = 2048,
				.maxDrawCommands = 512,
			});

			EXPECT_TRUE(scene.HasViews());
			EXPECT_EQ(scene.GetViewCount(), 2u);
			EXPECT_EQ(scene.FindView(StringId{ u8"mainview" }), &scene.GetView(mainViewHandle));
			EXPECT_EQ(scene.FindView(StringId{ u8"SHADOWVIEW" }), &scene.GetView(shadowViewHandle));
			EXPECT_EQ(mainView.GetResources().visibilityBuffer, Texture(24));
			EXPECT_EQ(shadowView.GetResources().drawCommandBuffer, Buffer(31));
		}

		TEST(GpuSceneTest, SortsBatchesPerView)
		{
			GpuScene scene{};
			const GpuSceneViewHandle viewHandle{
				scene.AddView(GpuSceneViewDesc{ .name = StringId{ u8"GpuMain" } }) };
			GpuSceneView& view{ scene.GetView(viewHandle) };

			view.AddBatch(MakeBatch(u8"Late", 30));
			view.AddBatch(MakeBatch(u8"Early", 10));
			view.AddBatch(MakeBatch(u8"Middle", 20));

			view.SortBatches();

			const zen::Span<const GpuDrawBatch> batches{ view.GetBatches() };
			ASSERT_EQ(batches.size(), 3u);
			EXPECT_EQ(batches[0].name, StringId{ u8"early" });
			EXPECT_EQ(batches[1].name, StringId{ u8"middle" });
			EXPECT_EQ(batches[2].name, StringId{ u8"late" });
		}

		TEST(GpuSceneTest, ResetViewsClearsFrameOwnedViewsButKeepsSceneResources)
		{
			GpuScene scene{};
			scene.SetResources(GpuSceneResources{
				.instanceDataBuffer = Buffer(1),
				.maxInstances = 64,
			});
			const GpuSceneViewHandle viewHandle{
				scene.AddView(GpuSceneViewDesc{ .name = StringId{ u8"TransientView" } }) };
			GpuSceneView& view{ scene.GetView(viewHandle) };
			view.AddBatch(MakeBatch(u8"Batch", 1));

			scene.ResetViews();

			EXPECT_FALSE(scene.HasViews());
			EXPECT_EQ(scene.GetViewCount(), 0u);
			EXPECT_EQ(scene.GetResources().instanceDataBuffer, Buffer(1));
			EXPECT_EQ(scene.GetResources().maxInstances, 64u);
		}
	}
}
