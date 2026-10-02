#include "GoldenTestCommon.h"
#include "../Shaders/Generated/GoldenShaders.h"
#include <ZnCore/Math/Color.h>
#include <ZnRhi/Rhi.h>
#include <cstdint>

// @thirdparty Begin - agfx
// ブレンド係数・ブレンド演算・アルファブレンドのテストは agfx の src/agfx/agfx_tests/tests/
// blend_common.{h,cpp} / test_draw_blend_factor.cpp / test_draw_blend_op.cpp と data/tests/golden を基に移植した。
// Copyright 2026 Amélie Heinrich
// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: Engine/Sources/RhiTests/Golden/LICENSE
namespace zen::test
{
	namespace
	{
		constexpr uint32_t kSize{ 128 };

		// Blend.slang の cbuffer BlendPush と一致。
		struct BlendPush
		{
			float color[4]{};
			float columnScale[4]{};
			float columnAlpha[4]{};
		};
		static_assert(sizeof(BlendPush) == 48);

		/**
		* アルファ側の係数。D3D12 はアルファ側に *Color の係数を許さないので、同じ意味のアルファ係数へ置き換える。
		*/
		[[nodiscard]] rhi::BlendFactor AlphaEquivalent(rhi::BlendFactor factor)
		{
			switch (factor)
			{
			case rhi::BlendFactor::SrcColor: return rhi::BlendFactor::SrcAlpha;
			case rhi::BlendFactor::InvSrcColor: return rhi::BlendFactor::InvSrcAlpha;
			case rhi::BlendFactor::DstColor: return rhi::BlendFactor::DstAlpha;
			case rhi::BlendFactor::InvDstColor: return rhi::BlendFactor::InvDstAlpha;
			default: return factor;
			}
		}
	}

	class GoldenBlendTest : public GoldenRhiTest
	{
	public:
		/**
		* 透明黒でクリア → 下地(色とアルファの違う暗い柱 3 本、ブレンドなし)→ 全面のソース (0.5, 0.25, 0.125, 0.25) を
		* 指定のブレンドで重ねた画像を返す。下地の色とアルファが柱ごとに違うので、dst の色・アルファを読む係数を区別できる。
		* ソースのアルファを 0.5 にしないのは、SrcAlpha と InvSrcAlpha が同じ倍率になって区別できなくなるため。
		*/
		[[nodiscard]] TestImage RenderBlend(rhi::BlendFactor src, rhi::BlendFactor dst, rhi::BlendOp op)
		{
			const LinearColor clear{ 0.0f, 0.0f, 0.0f, 0.0f };
			const rhi::TextureHandle target{ CreateTarget(kSize, kSize, rhi::TextureFormat::R8G8B8A8_Unorm, clear, rhi::TextureUsage::None, u8"BlendTarget") };

			rhi::GraphicsPipelineDesc desc{};
			desc.raster.cullMode = rhi::CullMode::None;
			desc.numColorTargets = 1;
			desc.colorFormats[0] = rhi::TextureFormat::R8G8B8A8_Unorm;
			desc.pixelShader = AsBytes(shaders::g_PsBlendColor);

			desc.vertexShader = AsBytes(shaders::g_VsBlendColumns);
			desc.debugName = u8"BlendDestinationPSO";
			const rhi::PipelineHandle destinationPso{ Device().CreateGraphicsPipeline(desc) };

			desc.vertexShader = AsBytes(shaders::g_VsBlendFullscreen);
			desc.blend[0] = { .blendEnable = true,
				.srcColor = src, .dstColor = dst, .colorOp = op,
				.srcAlpha = AlphaEquivalent(src), .dstAlpha = AlphaEquivalent(dst), .alphaOp = op, .writeMask = 0xF };
			desc.debugName = u8"BlendSourcePSO";
			const rhi::PipelineHandle sourcePso{ Device().CreateGraphicsPipeline(desc) };

			const BlendPush destination{ .columnScale = { 0.4f, 0.4f, 0.4f, 0.0f }, .columnAlpha = { 1.0f, 0.6f, 0.2f, 0.0f } };
			const BlendPush source{ .color = { 0.5f, 0.25f, 0.125f, 0.25f } };

			SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
				{
					ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::Rtv });
					rhi::RenderingInfo info{};
					info.numColorAttachments = 1;
					info.colorAttachments[0] = { .texture = target, .action = rhi::RenderTargetAction::Clear_Store, .clearColor = clear };
					ctx.BeginRendering(info);
					ctx.SetPipeline(destinationPso);
					ctx.SetPushConstants(destination);
					ctx.Draw(18);
					ctx.SetPipeline(sourcePso);
					ctx.SetPushConstants(source);
					ctx.Draw(6);
					ctx.EndRendering();
					ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Rtv, .after = rhi::PipelineAccess::CopySrc });
				});

			TestImage image{ ReadbackRgba8(target) };
			Device().DestroyPipeline(sourcePso);
			Device().DestroyPipeline(destinationPso);
			Device().DestroyTexture(target);
			return image;
		}
	};

	struct BlendCase
	{
		rhi::BlendFactor src;
		rhi::BlendFactor dst;
		rhi::BlendOp op;
		const char* golden;
	};

	class GoldenBlendCaseTest : public GoldenBlendTest, public ::testing::WithParamInterface<BlendCase>
	{
	};

	// UNORM8 への変換で理論値がちょうど x.5 になる画素がある(例: 0.5 + 102/255 → 229.5)。丸めの向きは GPU 依存なので許容 1。
	TEST_P(GoldenBlendCaseTest, DrawBlend)
	{
		const BlendCase& param{ GetParam() };
		const TestImage image{ RenderBlend(param.src, param.dst, param.op) };
		EXPECT_TRUE(MatchesGolden(image, param.golden, { .channelTolerance = 1 }));
	}

	// ブレンド係数: ソース側を各係数、デスティネーション側を One、演算 Add。
	INSTANTIATE_TEST_SUITE_P(Factors, GoldenBlendCaseTest, ::testing::Values(
		BlendCase{ rhi::BlendFactor::Zero, rhi::BlendFactor::One, rhi::BlendOp::Add, "draw_blend_factor_zero.png" },
		BlendCase{ rhi::BlendFactor::One, rhi::BlendFactor::One, rhi::BlendOp::Add, "draw_blend_factor_one.png" },
		BlendCase{ rhi::BlendFactor::SrcColor, rhi::BlendFactor::One, rhi::BlendOp::Add, "draw_blend_factor_src_color.png" },
		BlendCase{ rhi::BlendFactor::InvSrcColor, rhi::BlendFactor::One, rhi::BlendOp::Add, "draw_blend_factor_one_minus_src_color.png" },
		BlendCase{ rhi::BlendFactor::SrcAlpha, rhi::BlendFactor::One, rhi::BlendOp::Add, "draw_blend_factor_src_alpha.png" },
		BlendCase{ rhi::BlendFactor::InvSrcAlpha, rhi::BlendFactor::One, rhi::BlendOp::Add, "draw_blend_factor_one_minus_src_alpha.png" },
		BlendCase{ rhi::BlendFactor::DstColor, rhi::BlendFactor::One, rhi::BlendOp::Add, "draw_blend_factor_dst_color.png" },
		BlendCase{ rhi::BlendFactor::InvDstColor, rhi::BlendFactor::One, rhi::BlendOp::Add, "draw_blend_factor_one_minus_dst_color.png" },
		BlendCase{ rhi::BlendFactor::DstAlpha, rhi::BlendFactor::One, rhi::BlendOp::Add, "draw_blend_factor_dst_alpha.png" },
		BlendCase{ rhi::BlendFactor::InvDstAlpha, rhi::BlendFactor::One, rhi::BlendOp::Add, "draw_blend_factor_one_minus_dst_alpha.png" }),
		[](const ::testing::TestParamInfo<BlendCase>& info) { return GoldenCaseName(info.param.golden); });

	// ブレンド演算: 係数は両側 One(Min / Max は係数を無視する)。
	INSTANTIATE_TEST_SUITE_P(Ops, GoldenBlendCaseTest, ::testing::Values(
		BlendCase{ rhi::BlendFactor::One, rhi::BlendFactor::One, rhi::BlendOp::Add, "draw_blend_op_add.png" },
		BlendCase{ rhi::BlendFactor::One, rhi::BlendFactor::One, rhi::BlendOp::Subtract, "draw_blend_op_subtract.png" },
		BlendCase{ rhi::BlendFactor::One, rhi::BlendFactor::One, rhi::BlendOp::ReverseSubtract, "draw_blend_op_reverse_subtract.png" },
		BlendCase{ rhi::BlendFactor::One, rhi::BlendFactor::One, rhi::BlendOp::Min, "draw_blend_op_min.png" },
		BlendCase{ rhi::BlendFactor::One, rhi::BlendFactor::One, rhi::BlendOp::Max, "draw_blend_op_max.png" }),
		[](const ::testing::TestParamInfo<BlendCase>& info) { return GoldenCaseName(info.param.golden); });

	// 標準のアルファブレンド(SrcAlpha / InvSrcAlpha / Add)。
	INSTANTIATE_TEST_SUITE_P(AlphaBlend, GoldenBlendCaseTest, ::testing::Values(
		BlendCase{ rhi::BlendFactor::SrcAlpha, rhi::BlendFactor::InvSrcAlpha, rhi::BlendOp::Add, "draw_alpha_blend.png" }),
		[](const ::testing::TestParamInfo<BlendCase>& info) { return GoldenCaseName(info.param.golden); });
}
// @thirdparty End - agfx
