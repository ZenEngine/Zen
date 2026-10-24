#include "GoldenTestCommon.h"
#include "../Shaders/Generated/GoldenShaders.h"
#include <ZnCore/Math/Color.h>
#include <ZnRhi/Rhi.h>
#include <cstdint>
#include <vector>

// @thirdparty Begin - agfx
// 深度テスト・深度書き込み・深度クランプ・深度クリア値のテストは agfx の src/agfx/agfx_tests/tests/
// depth_common.{h,cpp} / test_depth_write.cpp / test_draw_depth_test.cpp / test_draw_depth_clamp.cpp と
// data/tests/golden を基に移植した。
// Copyright 2026 Amélie Heinrich
// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: Engine/Sources/RhiTests/Golden/LICENSE
namespace zen::test
{
	namespace
	{
		constexpr uint32_t kSize{ 128 };

		// Depth.slang の cbuffer DepthPush と一致。
		struct DepthPush
		{
			float depths[4]{};
			float tint[4]{ 1.0f, 1.0f, 1.0f, 1.0f };
		};
		static_assert(sizeof(DepthPush) == 32);

		/** 1 パス内のドロー 1 本。前のドローが残した深度に対して評価される。 */
		struct DepthDraw
		{
			bool fullscreen{ false };
			bool depthWrite{ false };
			bool depthClamp{ false };
			rhi::CompareOp compare{ rhi::CompareOp::Always };
			DepthPush push{};
		};

		/** 床: 全画面を z=0.5 で黒く塗り、深度を書く(柱の比較相手)。 */
		[[nodiscard]] DepthDraw Floor()
		{
			return DepthDraw{ .fullscreen = true, .depthWrite = true, .compare = rhi::CompareOp::Always,
				.push = { .depths = { 0.5f, 0.0f, 0.0f, 0.0f }, .tint = { 0.0f, 0.0f, 0.0f, 1.0f } } };
		}

		/** 柱 3 本を z = (0.25, 0.5, 0.75) で、深度は書かずに compare で描く。 */
		[[nodiscard]] DepthDraw Columns(rhi::CompareOp compare)
		{
			return DepthDraw{ .compare = compare, .push = { .depths = { 0.25f, 0.5f, 0.75f, 0.0f } } };
		}
	}

	class GoldenDepthTest : public GoldenRhiTest
	{
	public:
		/** カラー (0,0,0,1) / 深度 clearDepth でクリアし、draws を順に描いた画像を返す。 */
		[[nodiscard]] TestImage RenderDepth(float clearDepth, const std::vector<DepthDraw>& draws)
		{
			const LinearColor clear{ 0.0f, 0.0f, 0.0f, 1.0f };
			const rhi::TextureHandle color{ CreateTarget(kSize, kSize, rhi::TextureFormat::R8G8B8A8_Unorm, clear, rhi::TextureUsage::None, u8"DepthColor") };
			const rhi::TextureHandle depth{ CreateDepthTarget(kSize, kSize, rhi::TextureFormat::D32_Float, clearDepth, rhi::TextureUsage::None, u8"Depth") };

			std::vector<rhi::PipelineHandle> pipelines{};
			for (const DepthDraw& draw : draws)
			{
				rhi::GraphicsPipelineDesc desc{};
				desc.vertexShader = draw.fullscreen ? AsBytes(shaders::g_VsDepthFullscreen) : AsBytes(shaders::g_VsDepthColumns);
				desc.pixelShader = AsBytes(shaders::g_PsDepthColor);
				desc.raster.cullMode = rhi::CullMode::None;
				// 深度クランプ = クリップしない(D3D12 はクリップ無効時に z をビューポートの深度範囲へクランプする)。
				desc.raster.depthClipEnable = !draw.depthClamp;
				desc.depthStencil.depthTestEnable = true;
				desc.depthStencil.depthWriteEnable = draw.depthWrite;
				desc.depthStencil.depthCompareOp = draw.compare;
				desc.numColorTargets = 1;
				desc.colorFormats[0] = rhi::TextureFormat::R8G8B8A8_Unorm;
				desc.depthFormat = rhi::TextureFormat::D32_Float;
				desc.debugName = u8"DepthTestPSO";
				pipelines.push_back(Device().CreateGraphicsPipeline(desc));
			}

			SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
				{
					ctx.TextureLayoutBarrier({ .texture = color, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::Rtv });
					ctx.TextureLayoutBarrier({ .texture = depth, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::DsvWrite });
					rhi::RenderingInfo info{};
					info.numColorAttachments = 1;
					info.colorAttachments[0] = { .texture = color, .action = rhi::RenderTargetAction::Clear_Store, .clearColor = clear };
					info.depthStencil = { .texture = depth, .depthAction = rhi::DepthStencilTargetAction::Clear_Store, .clearDepth = clearDepth };
					ctx.BeginRendering(info);
					for (size_t i{ 0 }; i < draws.size(); ++i)
					{
						ctx.SetPipeline(pipelines[i]);
						ctx.SetPushConstants(draws[i].push);
						ctx.Draw(draws[i].fullscreen ? 6u : 18u);
					}
					ctx.EndRendering();
					ctx.TextureLayoutBarrier({ .texture = color, .before = rhi::PipelineAccess::Rtv, .after = rhi::PipelineAccess::CopySrc });
				});

			TestImage image{ ReadbackRgba8(color) };
			for (const rhi::PipelineHandle pipeline : pipelines)
			{
				Device().DestroyPipeline(pipeline);
			}
			Device().DestroyTexture(depth);
			Device().DestroyTexture(color);
			return image;
		}
	};

	// 柱を深度書き込みありで描くと、後から描く奥(z=0.75、LESS)の灰色が柱の部分だけ弾かれる。
	TEST_F(GoldenDepthTest, DepthWriteEnabled)
	{
		const TestImage image{ RenderDepth(1.0f, {
			{ .depthWrite = true, .compare = rhi::CompareOp::Always, .push = { .depths = { 0.5f, 0.5f, 0.5f, 0.0f } } },
			{ .fullscreen = true, .compare = rhi::CompareOp::Less, .push = { .depths = { 0.75f, 0.0f, 0.0f, 0.0f }, .tint = { 0.5f, 0.5f, 0.5f, 1.0f } } } }) };
		EXPECT_TRUE(MatchesGolden(image, "depth_write_enabled.png"));
	}

	// 柱が深度を書かなければ、灰色が全面を上書きする(書き込み有効と対で「何も描かれなかった」を排除する)。
	TEST_F(GoldenDepthTest, DepthWriteDisabled)
	{
		const TestImage image{ RenderDepth(1.0f, {
			{ .depthWrite = false, .compare = rhi::CompareOp::Always, .push = { .depths = { 0.5f, 0.5f, 0.5f, 0.0f } } },
			{ .fullscreen = true, .compare = rhi::CompareOp::Less, .push = { .depths = { 0.75f, 0.0f, 0.0f, 0.0f }, .tint = { 0.5f, 0.5f, 0.5f, 1.0f } } } }) };
		EXPECT_TRUE(MatchesGolden(image, "depth_write_disabled.png"));
	}

	// 比較関数 8 種: 床(z=0.5)に対して柱 (0.25, 0.5, 0.75) のどれが残るか。
	struct DepthCompareCase
	{
		rhi::CompareOp compare;
		const char* golden;
	};

	class GoldenDepthCompareTest : public GoldenDepthTest, public ::testing::WithParamInterface<DepthCompareCase>
	{
	};

	TEST_P(GoldenDepthCompareTest, DrawDepthTest)
	{
		const DepthCompareCase& param{ GetParam() };
		const TestImage image{ RenderDepth(1.0f, { Floor(), Columns(param.compare) }) };
		EXPECT_TRUE(MatchesGolden(image, param.golden));
	}

	INSTANTIATE_TEST_SUITE_P(CompareOps, GoldenDepthCompareTest, ::testing::Values(
		DepthCompareCase{ rhi::CompareOp::Never, "draw_depth_test_never.png" },
		DepthCompareCase{ rhi::CompareOp::Less, "draw_depth_test_less.png" },
		DepthCompareCase{ rhi::CompareOp::Equal, "draw_depth_test_equal.png" },
		DepthCompareCase{ rhi::CompareOp::LessEqual, "draw_depth_test_less_equal.png" },
		DepthCompareCase{ rhi::CompareOp::Greater, "draw_depth_test_greater.png" },
		DepthCompareCase{ rhi::CompareOp::NotEqual, "draw_depth_test_not_equal.png" },
		DepthCompareCase{ rhi::CompareOp::GreaterEqual, "draw_depth_test_greater_equal.png" },
		DepthCompareCase{ rhi::CompareOp::Always, "draw_depth_test_always.png" }),
		[](const ::testing::TestParamInfo<DepthCompareCase>& info) { return GoldenCaseName(info.param.golden); });

	// クリア深度 0.5 に対して LESS: 手前(0.25)の赤だけが残る(クリア値が無視されると 3 本とも通る)。
	TEST_F(GoldenDepthTest, DrawDepthClearValue)
	{
		const TestImage image{ RenderDepth(0.5f, { Columns(rhi::CompareOp::Less) }) };
		EXPECT_TRUE(MatchesGolden(image, "draw_depth_clear_value.png"));
	}

	// 柱 z = (-0.5, 0.5, 1.5)。クランプ無効なら深度範囲外の 2 本はクリップされ、緑だけ残る。
	TEST_F(GoldenDepthTest, DrawDepthClampDisabled)
	{
		const TestImage image{ RenderDepth(1.0f, {
			{ .depthClamp = false, .compare = rhi::CompareOp::Always, .push = { .depths = { -0.5f, 0.5f, 1.5f, 0.0f } } } }) };
		EXPECT_TRUE(MatchesGolden(image, "draw_depth_clamp_disabled.png"));
	}

	// クランプ有効なら 3 本とも描かれる。
	TEST_F(GoldenDepthTest, DrawDepthClampEnabled)
	{
		const TestImage image{ RenderDepth(1.0f, {
			{ .depthClamp = true, .compare = rhi::CompareOp::Always, .push = { .depths = { -0.5f, 0.5f, 1.5f, 0.0f } } } }) };
		EXPECT_TRUE(MatchesGolden(image, "draw_depth_clamp_enabled.png"));
	}
}
// @thirdparty End - agfx
