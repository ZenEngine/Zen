#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/TemporalHistoryKey.h>
#include <ZnRhi/Rhi.h>
#include <gtest/gtest.h>
#include <memory>

// HistoryTexture の有効化・確定の契約: 実行後 commit / 世代(epoch)一括無効化 / フレーム連続性。
// GPU の中身は見ない(valid の遷移だけ)。書き手は「UAV Write + SideEffect」の no-op パスで表現する。
namespace zen::test
{
	namespace
	{
		class HistoryTextureTest : public ::testing::Test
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
			void TearDown() override
			{
				if (_device)
				{
					_device->WaitIdle();
				}
			}

			[[nodiscard]] rhi::Device& Device() { return *_device; }
			[[nodiscard]] RenderGraphResourcePool& Pool() { return *_pool; }

			[[nodiscard]] static rhi::TextureDesc Desc()
			{
				rhi::TextureDesc desc{};
				desc.width = 16;
				desc.height = 16;
				desc.format = rhi::TextureFormat::R16G16B16A16_Float;
				desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::UnorderedAccess;
				return desc;
			}

			/** 1 フレーム分: Import → (書き手を積む) → Compile → (execute) → valid を返す。 */
			bool Frame(HistoryTexture& history, uint64_t frameIndex, uint32_t epoch, bool addWriter, bool execute)
			{
				RenderGraph graph{ Device(), Pool() };
				const HistoryTextureHandles handles{ history.Import(graph, Desc(), TemporalHistoryKey{ .frameIndex = frameIndex, .epoch = epoch }) };
				if (addWriter)
				{
					graph.AddComputePass<int>(u8"WriteCur",
						[&](ComputePassBuilder& builder, int&)
						{
							(void)builder.Write(graph.CreateUAV(handles.cur));
							builder.SideEffect();
						},
						[](const RenderGraphRegistry&, const int&, rhi::CommandContext&) {});
				}
				graph.Compile();
				if (execute)
				{
					Device().WaitCpu(graph.Execute());
				}
				return handles.valid;
			}

		private:
			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
		};
	}

	// 通常の連続フレーム: 初回 false、実行後は次フレームで true。
	TEST_F(HistoryTextureTest, BecomesValidAfterExecutedWrite)
	{
		HistoryTexture history{ Device(), u8"Test" };
		EXPECT_FALSE(Frame(history, 10, 1, true, true));
		EXPECT_TRUE(Frame(history, 11, 1, true, true));
		EXPECT_TRUE(Frame(history, 12, 1, true, true));
	}

	// Compile だけで実行しなかったフレームは状態を進めない(未書き込みのテクスチャを prev にしない)。
	TEST_F(HistoryTextureTest, CompileOnlyDoesNotCommit)
	{
		HistoryTexture history{ Device(), u8"Test" };
		EXPECT_FALSE(Frame(history, 10, 1, true, /*execute*/ false));
		// 確定していないので次フレームも履歴なし。
		EXPECT_FALSE(Frame(history, 11, 1, true, true));
		EXPECT_TRUE(Frame(history, 12, 1, true, true));
	}

	// 書き手が無い(= cull される/積まれない)フレームは確定せず、確定済み履歴は連続性が切れて無効になる。
	TEST_F(HistoryTextureTest, UnwrittenCurIsNotCommitted)
	{
		HistoryTexture history{ Device(), u8"Test" };
		EXPECT_FALSE(Frame(history, 10, 1, true, true));
		EXPECT_TRUE(Frame(history, 11, 1, /*addWriter*/ false, true)); // 11 では prev(10 の cur)は有効
		// 11 は書かれていない = 確定フレームは 10 のまま → 12 は 10+1 ではないので無効。
		EXPECT_FALSE(Frame(history, 12, 1, true, true));
		EXPECT_TRUE(Frame(history, 13, 1, true, true));
	}

	// 世代が進んだフレームは無効(カメラカット・シーン差し替え)。
	TEST_F(HistoryTextureTest, EpochChangeInvalidates)
	{
		HistoryTexture history{ Device(), u8"Test" };
		EXPECT_FALSE(Frame(history, 10, 1, true, true));
		EXPECT_TRUE(Frame(history, 11, 1, true, true));
		EXPECT_FALSE(Frame(history, 12, 2, true, true));
		EXPECT_TRUE(Frame(history, 13, 2, true, true));
	}

	// フレームが飛んだら無効(TAA OFF→ON、描画スキップ、長い非表示)。
	TEST_F(HistoryTextureTest, FrameGapInvalidates)
	{
		HistoryTexture history{ Device(), u8"Test" };
		EXPECT_FALSE(Frame(history, 10, 1, true, true));
		EXPECT_TRUE(Frame(history, 11, 1, true, true));
		EXPECT_FALSE(Frame(history, 20, 1, true, true));
		EXPECT_TRUE(Frame(history, 21, 1, true, true));
	}

	// 明示 Invalidate も次フレームだけ無効。
	TEST_F(HistoryTextureTest, ExplicitInvalidate)
	{
		HistoryTexture history{ Device(), u8"Test" };
		EXPECT_FALSE(Frame(history, 10, 1, true, true));
		history.Invalidate();
		EXPECT_FALSE(Frame(history, 11, 1, true, true));
		EXPECT_TRUE(Frame(history, 12, 1, true, true));
	}
}
