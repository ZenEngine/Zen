#include <ZnRenderCore/ShaderConstantSlot.h>
#include "Common/SpdPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Strings/String.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <vector>

// SpdPass(単一パスのミップチェーン生成)を実 GPU で実行し、縮小結果をリードバックして数値検証する。
// 死蔵していた SPD シェーダが正しく配線されている(定数・タイル数・per-mip 配列 UAV・raw バッファの
// アトミック受け渡し)ことを、小サイズ(単一ワークグループ)と大サイズ(mip6 受け渡し経路)の両方で確かめる。
namespace zen::test
{
	namespace
	{
		class SpdPassTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::DebugLayer, .rootSignature = zen::MakeGlobalRootSignatureDesc() });
				if (!_device)
				{
					GTEST_SKIP() << "RHI デバイスを生成できません。";
				}
				_device->ClearValidationMessages();
				_pool = std::make_unique<RenderGraphResourcePool>(*_device);
				_shaders = std::make_unique<ShaderLibrary>();
				_psoCache = std::make_unique<PsoCache>(*_device);
			}

			void TearDown() override
			{
				if (!_device)
				{
					return;
				}
				_device->WaitIdle();
				for (const String& message : _device->DrainValidationMessages())
				{
					const char* text{ AsChar(message.c_str()) };
					if (std::strstr(text, "WARNING") != nullptr) { continue; } // WARNING は最適化ヒントなので無視
					ADD_FAILURE() << text;
				}
			}

			[[nodiscard]] rhi::Device& Device() { return *_device; }

			void SubmitAndWait(const std::function<void(rhi::CommandContext&)>& record)
			{
				rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
				record(*context);
				rhi::CommandContext* contexts[]{ context };
				const rhi::SyncPoint syncPoint{ _device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts) };
				_device->WaitCpu(syncPoint);
			}

			/** R32_Float テクスチャの 1 ミップを float 配列として読み戻す(CopySrc レイアウト前提)。 */
			[[nodiscard]] std::vector<float> ReadbackR32(rhi::TextureHandle texture, uint32_t mip,
				uint32_t mipWidth, uint32_t mipHeight)
			{
				const rhi::TextureUploadLayout layout{ _device->GetTextureUploadLayout(texture, mip) };
				const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = layout.totalBytes,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"SpdReadback" }) };

				SubmitAndWait([&](rhi::CommandContext& context)
					{
						context.CopyTextureToBuffer(readback, 0, texture, mip, 0);
					});

				std::vector<float> pixels(static_cast<size_t>(mipWidth) * mipHeight);
				const uint8_t* mapped{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
				for (uint32_t y{ 0 }; y < mipHeight; ++y)
				{
					std::memcpy(pixels.data() + static_cast<size_t>(y) * mipWidth,
						mapped + static_cast<size_t>(y) * layout.rowPitchInBytes,
						static_cast<size_t>(mipWidth) * sizeof(float));
				}
				_device->DestroyBuffer(readback);
				return pixels;
			}

			/** 既知の値パターンを持つ R32_Float ソースを作り、SrvCompute レイアウトまで上げる。 */
			[[nodiscard]] rhi::TextureHandle CreateSource(uint32_t size, const std::function<float(uint32_t, uint32_t)>& value)
			{
				rhi::TextureCreateDesc desc{};
				desc.width = size;
				desc.height = size;
				desc.format = rhi::TextureFormat::R32_Float;
				desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
				desc.debugName = u8"SpdSource";
				const rhi::TextureHandle source{ _device->CreateTexture(desc) };

				const rhi::TextureUploadLayout layout{ _device->GetTextureUploadLayout(source, 0) };
				const rhi::BufferHandle staging{ _device->CreateBuffer({ .sizeInBytes = layout.totalBytes,
					.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"SpdStaging" }) };
				uint8_t* mapped{ static_cast<uint8_t*>(_device->GetMappedAddress(staging)) };
				for (uint32_t y{ 0 }; y < size; ++y)
				{
					for (uint32_t x{ 0 }; x < size; ++x)
					{
						const float v{ value(x, y) };
						std::memcpy(mapped + static_cast<size_t>(y) * layout.rowPitchInBytes + x * sizeof(float), &v, sizeof(float));
					}
				}
				SubmitAndWait([&](rhi::CommandContext& context)
					{
						context.TextureLayoutBarrier({ .texture = source, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::CopyDst });
						context.CopyBufferToTexture(source, 0, 0, staging, 0);
						context.TextureLayoutBarrier({ .texture = source, .before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::SrvCompute });
					});
				_device->DestroyBuffer(staging);
				return source;
			}

			[[nodiscard]] rhi::TextureHandle CreateChain(uint32_t size, uint16_t numMips)
			{
				rhi::TextureCreateDesc desc{};
				desc.width = size;
				desc.height = size;
				desc.format = rhi::TextureFormat::R32_Float;
				desc.numMipLevels = static_cast<uint8_t>(numMips);
				desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopySource;
				desc.debugName = u8"SpdChain";
				return _device->CreateTexture(desc);
			}

			void RunSpd(rhi::TextureHandle source, uint32_t sourceSize, rhi::TextureHandle chain,
				uint16_t numLevels, SpdReduction reduction)
			{
				SpdPass spd{ *_device, *_shaders, *_psoCache };
				RenderGraph graph{ *_device, *_pool };
				const RGTextureHandle rgSource{ graph.ImportTexture(u8"SpdSource", source,
					_device->GetTextureDesc(source), rhi::PipelineAccess::SrvCompute, rhi::PipelineAccess::SrvCompute) };
				const RGTextureHandle rgChain{ graph.ImportTexture(u8"SpdChain", chain,
					_device->GetTextureDesc(chain), rhi::PipelineAccess::Undefined, rhi::PipelineAccess::CopySrc) };

				const RGTextureSRV sourceView{ graph.CreateSRV(rgSource, RGTextureSubresourceRange::Mip(0),
					rhi::TextureViewColorSpace::Default, rhi::TextureViewDimension::Texture2DArray) };
				spd.AddPass(graph, sourceView, sourceSize, sourceSize, sourceSize / 2, sourceSize / 2,
				rgChain, 0, numLevels, reduction);

				graph.Compile();
				const rhi::SyncPoint syncPoint{ graph.Execute() };
				_device->WaitCpu(syncPoint);
			}

		private:
			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<PsoCache> _psoCache{};
		};
	}

	// 8x8 ソース(単一ワークグループ、mips=3、アトミック未使用)の Min 縮小を検証する。
	// 出力レベル 0 = ソースの各 2x2 ブロックの最小値、最上位 mip = 全体の最小値。
	TEST_F(SpdPassTest, MinReducesBlocks)
	{
		constexpr uint32_t kSize{ 8 };
		// value(x,y) = x + y*8。2x2 ブロック (bx,by) の最小値は左上 = 2bx + 16by。
		const auto value{ [](uint32_t x, uint32_t y) { return static_cast<float>(x + y * kSize); } };
		const rhi::TextureHandle source{ CreateSource(kSize, value) };
		const rhi::TextureHandle chain{ CreateChain(kSize, 3) }; // mip0=4x4, mip1=2x2, mip2=1x1

		RunSpd(source, kSize, chain, 3, SpdReduction::Min);

		const std::vector<float> mip0{ ReadbackR32(chain, 0, 4, 4) };
		EXPECT_FLOAT_EQ(mip0[0], 0.0f);                 // ブロック(0,0) 最小 = value(0,0)
		EXPECT_FLOAT_EQ(mip0[3 + 3 * 4], 54.0f);        // ブロック(3,3) 最小 = value(6,6)=54
		EXPECT_FLOAT_EQ(mip0[1 + 0 * 4], 2.0f);         // ブロック(1,0) 最小 = value(2,0)=2

		const std::vector<float> top{ ReadbackR32(chain, 2, 1, 1) };
		EXPECT_FLOAT_EQ(top[0], 0.0f);                  // 全体最小 = value(0,0)=0

		Device().DestroyTexture(chain);
		Device().DestroyTexture(source);
	}

	// 8x8 ソースの Average 縮小(出力レベル 0 = 各 2x2 ブロックの平均)。
	TEST_F(SpdPassTest, AverageReducesBlocks)
	{
		constexpr uint32_t kSize{ 8 };
		const auto value{ [](uint32_t x, uint32_t y) { return static_cast<float>(x + y * kSize); } };
		const rhi::TextureHandle source{ CreateSource(kSize, value) };
		const rhi::TextureHandle chain{ CreateChain(kSize, 3) };

		RunSpd(source, kSize, chain, 3, SpdReduction::Average);

		const std::vector<float> mip0{ ReadbackR32(chain, 0, 4, 4) };
		// ブロック(0,0) = mean(0,1,8,9) = 4.5。
		EXPECT_FLOAT_EQ(mip0[0], 4.5f);
		// ブロック(3,3) = mean(54,55,62,63) = 58.5。
		EXPECT_FLOAT_EQ(mip0[3 + 3 * 4], 58.5f);

		Device().DestroyTexture(chain);
		Device().DestroyTexture(source);
	}

	// 128x128 の定数ソース(mips=7、複数ワークグループ + mip6 のアトミック受け渡し経路)。
	// 定数の Min はどのミップでも定数。最深ミップ(1x1)が正しい値なら受け渡し経路が機能している。
	TEST_F(SpdPassTest, MinLargeConstantExercisesScratchPath)
	{
		constexpr uint32_t kSize{ 128 };
		constexpr float kValue{ 0.375f };
		const rhi::TextureHandle source{ CreateSource(kSize, [](uint32_t, uint32_t) { return kValue; }) };
		const rhi::TextureHandle chain{ CreateChain(kSize, 7) }; // mip0=64 .. mip6=1x1

		RunSpd(source, kSize, chain, 7, SpdReduction::Min);

		const std::vector<float> deepest{ ReadbackR32(chain, 6, 1, 1) };
		EXPECT_FLOAT_EQ(deepest[0], kValue);
		const std::vector<float> mid{ ReadbackR32(chain, 3, 8, 8) };
		EXPECT_FLOAT_EQ(mid[0], kValue);
		EXPECT_FLOAT_EQ(mid[7 + 7 * 8], kValue);

		Device().DestroyTexture(chain);
		Device().DestroyTexture(source);
	}
}
