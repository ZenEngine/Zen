#include "GoldenTestCommon.h"
#include "../Shaders/Generated/GoldenShaders.h"
#include <ZnCore/Math/Color.h>
#include <ZnRhi/Rhi.h>
#include <cstdint>

// @thirdparty Begin - agfx
// MRT のテスト(2 枚へ別々のランプを書き、コンピュートで合算して照合する)は agfx の src/agfx/agfx_tests/tests/
// mrt_common.{h,cpp} / test_mrt.cpp と data/tests/golden を基に移植した。
// Copyright 2026 Amélie Heinrich
// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: Engine/Sources/RhiTests/Golden/LICENSE
namespace zen::test
{
	namespace
	{
		constexpr uint32_t kSize{ 128 };

		// Mrt.slang の cbuffer MrtPush と一致。
		struct MrtPush
		{
			uint32_t source0{ 0 };
			uint32_t source1{ 0 };
			uint32_t destination{ 0 };
			uint32_t width{ 0 };
			uint32_t height{ 0 };
			uint32_t pad[3]{};
		};
		static_assert(sizeof(MrtPush) == 32);
	}

	// ターゲット 0 に赤 = x、ターゲット 1 に緑 = y を同時に書き、合算が (x, y, 0, 255) になること。
	// 2 枚に同じものを書く・取り違える・片方しか書かない失敗はどれも合算が崩れる。
	TEST_F(GoldenRhiTest, Mrt)
	{
		const LinearColor clear{ 0.0f, 0.0f, 0.0f, 1.0f };
		const rhi::TextureHandle target0{ CreateTarget(kSize, kSize, rhi::TextureFormat::R8G8B8A8_Unorm, clear, rhi::TextureUsage::ShaderResource, u8"MrtTarget0") };
		const rhi::TextureHandle target1{ CreateTarget(kSize, kSize, rhi::TextureFormat::R8G8B8A8_Unorm, clear, rhi::TextureUsage::ShaderResource, u8"MrtTarget1") };

		rhi::TextureCreateDesc destDesc{};
		destDesc.width = kSize;
		destDesc.height = kSize;
		destDesc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
		destDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::CopySource;
		destDesc.debugName = u8"MrtSum";
		const rhi::TextureHandle dest{ Device().CreateTexture(destDesc) };

		rhi::GraphicsPipelineDesc graphicsDesc{};
		graphicsDesc.vertexShader = AsBytes(shaders::g_VsMrtFullscreen);
		graphicsDesc.pixelShader = AsBytes(shaders::g_PsMrtRamps);
		graphicsDesc.raster.cullMode = rhi::CullMode::None;
		graphicsDesc.numColorTargets = 2;
		graphicsDesc.colorFormats[0] = rhi::TextureFormat::R8G8B8A8_Unorm;
		graphicsDesc.colorFormats[1] = rhi::TextureFormat::R8G8B8A8_Unorm;
		graphicsDesc.debugName = u8"MrtRampsPSO";
		const rhi::PipelineHandle rampsPso{ Device().CreateGraphicsPipeline(graphicsDesc) };
		const rhi::PipelineHandle addPso{ Device().CreateComputePipeline({ .computeShader = AsBytes(shaders::g_CsMrtAdd), .debugName = u8"MrtAddPSO" }) };

		const MrtPush push{ .source0 = Device().GetSrvIndex(target0), .source1 = Device().GetSrvIndex(target1),
			.destination = Device().GetUavIndex(dest), .width = kSize, .height = kSize };

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				const rhi::TextureBarrier toRtv[]{
					{ .texture = target0, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::Rtv },
					{ .texture = target1, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::Rtv },
					{ .texture = dest, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::UavCompute } };
				ctx.TextureLayoutBarrier(toRtv);
				rhi::RenderingInfo info{};
				info.numColorAttachments = 2;
				info.colorAttachments[0] = { .texture = target0, .action = rhi::RenderTargetAction::Clear_Store, .clearColor = clear };
				info.colorAttachments[1] = { .texture = target1, .action = rhi::RenderTargetAction::Clear_Store, .clearColor = clear };
				ctx.BeginRendering(info);
				ctx.SetPipeline(rampsPso);
				ctx.Draw(3);
				ctx.EndRendering();

				const rhi::TextureBarrier toSrv[]{
					{ .texture = target0, .before = rhi::PipelineAccess::Rtv, .after = rhi::PipelineAccess::SrvCompute },
					{ .texture = target1, .before = rhi::PipelineAccess::Rtv, .after = rhi::PipelineAccess::SrvCompute } };
				ctx.TextureLayoutBarrier(toSrv);
				ctx.SetPipeline(addPso);
				ctx.SetPushConstants(push);
				ctx.Dispatch(kSize / 8, kSize / 8);
				ctx.TextureLayoutBarrier({ .texture = dest, .before = rhi::PipelineAccess::UavCompute, .after = rhi::PipelineAccess::CopySrc });
			});

		const TestImage image{ ReadbackRgba8(dest) };

		// golden より先に式で確かめる(golden を差し替えても壊れた出力が正解にならないように)。
		uint32_t wrong{ 0 };
		for (uint32_t y{ 0 }; y < kSize; ++y)
		{
			for (uint32_t x{ 0 }; x < kSize; ++x)
			{
				const uint8_t* p{ image.PixelAt(x, y) };
				wrong += (p[0] != x || p[1] != y || p[2] != 0 || p[3] != 255) ? 1u : 0u;
			}
		}
		EXPECT_EQ(wrong, 0u) << "合算がターゲット 0 の赤ランプ + ターゲット 1 の緑ランプになっていない";
		EXPECT_TRUE(MatchesGolden(image, "mrt.png", { .channelTolerance = 0 }));

		Device().DestroyPipeline(addPso);
		Device().DestroyPipeline(rampsPso);
		Device().DestroyTexture(dest);
		Device().DestroyTexture(target1);
		Device().DestroyTexture(target0);
	}
}
// @thirdparty End - agfx
