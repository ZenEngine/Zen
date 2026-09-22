#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRhi/Rhi.h>
#include <gtest/gtest.h>
#include <memory>

namespace zen::test
{
	namespace
	{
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
