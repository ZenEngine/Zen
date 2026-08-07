#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnCore/Misc/StringId.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphBlackboard.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRhi/Rhi.h>
#include <gtest/gtest.h>
#include <memory>

namespace zen::test
{
	namespace
	{
		// ---- Blackboard 単体(デバイス不要)。 ----

		struct SceneTexturesEntry final
		{
			RGTextureHandle color{};
			RGTextureHandle depth{};
		};

		TEST(RenderGraphBlackboard, SetGetRoundTrip)
		{
			RenderGraphBlackboard blackboard{};
			const StringId key{ u8"SceneTextures" };
			EXPECT_FALSE(blackboard.Contains(key));

			const SceneTexturesEntry entry{ RGTextureHandle{ .index = 3 }, RGTextureHandle{ .index = 7 } };
			blackboard.Set(key, entry);
			EXPECT_TRUE(blackboard.Contains(key));

			const SceneTexturesEntry loaded{ blackboard.Get<SceneTexturesEntry>(key) };
			EXPECT_EQ(loaded.color.index, entry.color.index);
			EXPECT_EQ(loaded.depth.index, entry.depth.index);
		}

		TEST(RenderGraphBlackboard, OverwriteReplacesValue)
		{
			RenderGraphBlackboard blackboard{};
			const StringId key{ u8"SceneColor" };
			blackboard.Set(key, RGTextureHandle{ .index = 1 });
			blackboard.Set(key, RGTextureHandle{ .index = 9 }); // 物理差し替え=上書き
			EXPECT_EQ(blackboard.Get<RGTextureHandle>(key).index, 9);
		}

		TEST(RenderGraphBlackboard, TryGetRejectsSizeMismatch)
		{
			RenderGraphBlackboard blackboard{};
			const StringId key{ u8"SceneColor" };
			blackboard.Set(key, RGTextureHandle{ .index = 1 });

			SceneTexturesEntry wrongType{};
			EXPECT_FALSE(blackboard.TryGet(key, wrongType)); // サイズ不一致(型違い)は失敗
			RGTextureHandle correct{};
			EXPECT_TRUE(blackboard.TryGet(key, correct));
			EXPECT_EQ(correct.index, 1);
		}

		// ---- version-less 意味論(要デバイス)。 ----

		class RenderGraphVersionlessTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Disabled, .rootSignature = zen::MakeGlobalRootSignatureDesc() });
				if (!_device)
				{
					GTEST_SKIP() << "RHI device is not available.";
				}
				_pool = std::make_unique<RenderGraphResourcePool>(*_device);
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
		};

		// write 後に**古いハンドル**で Read しても、宣言時点の最新バージョンへ自動束縛される
		// (旧仕様では version 不一致の Expects で落ちていた回帰の検証)。
		TEST_F(RenderGraphVersionlessTest, ReadAfterWriteWithStaleHandleBindsToLatest)
		{
			RenderGraph graph{ *_device, *_pool };

			rhi::TextureDesc desc{};
			desc.width = 16;
			desc.height = 16;
			desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
			desc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
			const RGTextureHandle texture{ graph.CreateTexture(u8"VersionlessTarget", desc) };

			struct WritePassData
			{
				RGTextureHandle target{};
			};
			(void)graph.AddRasterPass<WritePassData>(
				u8"Write",
				[&](RasterPassBuilder& builder, WritePassData& passData)
				{
					// 返り値ハンドルを**あえて捨てる**(旧 API ではこの後の Read が古い version になる)。
					passData.target = builder.UseColorTarget(graph.CreateRTV(texture), rhi::RenderTargetAction::Clear_Store);
				},
				[](const RenderGraphRegistry&, const WritePassData&, rhi::CommandContext&) {});

			struct ReadPassData
			{
				RGTextureSRV input{};
			};
			(void)graph.AddComputePass<ReadPassData>(
				u8"Read",
				[&](ComputePassBuilder& builder, ReadPassData& passData)
				{
					passData.input = builder.Read(graph.CreateSRV(texture)); // 古いハンドル=v0 のまま
					builder.SideEffect();
				},
				[](const RenderGraphRegistry&, const ReadPassData&, rhi::CommandContext&) {});

			graph.Compile(); // 旧仕様ならここに到達する前(Read 宣言時)に Expects で落ちる
			SUCCEED();
		}
	}
}
