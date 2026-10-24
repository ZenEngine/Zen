#include "RhiTestFixture.h"
#include "../Shaders/Generated/TestShaders.h"
#include <cstdint>
#include <ZnCore/Math/Color.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnRhi/RhiFwd.h>
#include "TestImage.h"

namespace zen::test
{
	namespace
	{
		constexpr uint32_t kSize{ 256 };
		const LinearColor kBlack{ 0.0f, 0.0f, 0.0f, 1.0f };

		// Geometry.slang の cbuffer Push と一致(HLSL パッキング: float4 は 16B 境界)。
		struct GeomPush
		{
			uint32_t vbIndex{ 0 };
			uint32_t vbOffset{ 0 };
			uint32_t _pad0[2]{};
			float pushColor[4]{};
			uint32_t discardWidth{ 0 };
		};

		[[nodiscard]] rhi::TextureHandle CreateDepthStencil(rhi::Device& device)
		{
			rhi::TextureCreateDesc desc{};
			desc.width = kSize;
			desc.height = kSize;
			desc.format = rhi::TextureFormat::D32_Float_S8_Uint;
			desc.usage = rhi::TextureUsage::DepthStencil | rhi::TextureUsage::ShaderResource;
			desc.clearDepth = 0.0f;
			desc.clearStencil = 0;
			desc.debugName = u8"StencilDS";
			return device.CreateTexture(desc);
		}
	}

	// ステンシルマスク: パス 1 で中央三角形の領域へ参照値 1 を書き(色は書かない)、
	// パス 2 で「ステンシル == 1」の画素だけ全画面の色を通す。三角形内だけ色が付く。
	TEST_F(RhiTest, StencilMaskLimitsFullscreenDraw)
	{
		const rhi::TextureHandle color{ CreateColorTarget(kSize, kBlack, "StencilColor") };
		const rhi::TextureHandle depthStencil{ CreateDepthStencil(Device()) };
		ASSERT_TRUE(depthStencil.IsValid());

		// パス 1: 三角形でステンシルを 1 にする。カラー書き込みマスク 0。
		rhi::GraphicsPipelineDesc writeDesc{};
		writeDesc.vertexShader = AsBytes(shaders::g_VsColor);
		writeDesc.pixelShader = AsBytes(shaders::g_PsColor);
		writeDesc.raster.cullMode = rhi::CullMode::None;
		writeDesc.depthStencil.stencilTestEnable = true;
		writeDesc.depthStencil.frontFace = { .compareOp = rhi::CompareOp::Always, .passOp = rhi::StencilOp::Replace };
		writeDesc.depthStencil.backFace = writeDesc.depthStencil.frontFace;
		writeDesc.blend[0].writeMask = 0;
		writeDesc.numColorTargets = 1;
		writeDesc.colorFormats[0] = rhi::TextureFormat::R8G8B8A8_Unorm;
		writeDesc.depthFormat = rhi::TextureFormat::D32_Float_S8_Uint;
		writeDesc.debugName = u8"StencilWritePSO";
		const rhi::PipelineHandle writePso{ Device().CreateGraphicsPipeline(writeDesc) };
		ASSERT_TRUE(writePso.IsValid());

		// パス 2: 全画面。ステンシル Equal(参照 1)で合格した画素だけ白を書く。読み取り専用 DSV。
		rhi::GraphicsPipelineDesc testDesc{};
		testDesc.vertexShader = AsBytes(shaders::g_VsFullscreenGeom);
		testDesc.pixelShader = AsBytes(shaders::g_PsPushColor);
		testDesc.raster.cullMode = rhi::CullMode::None;
		testDesc.depthStencil.stencilTestEnable = true;
		testDesc.depthStencil.stencilWriteMask = 0; // readOnly DSV と整合(書かない)
		testDesc.depthStencil.frontFace = { .compareOp = rhi::CompareOp::Equal };
		testDesc.depthStencil.backFace = testDesc.depthStencil.frontFace;
		testDesc.numColorTargets = 1;
		testDesc.colorFormats[0] = rhi::TextureFormat::R8G8B8A8_Unorm;
		testDesc.depthFormat = rhi::TextureFormat::D32_Float_S8_Uint;
		testDesc.debugName = u8"StencilTestPSO";
		const rhi::PipelineHandle testPso{ Device().CreateGraphicsPipeline(testDesc) };
		ASSERT_TRUE(testPso.IsValid());

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				const rhi::TextureBarrier begin[]{
					{ .texture = color, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::Rtv },
					{ .texture = depthStencil, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::DsvWrite } };
				ctx.TextureLayoutBarrier(begin);

				// パス 1: ステンシルをクリア(0)してから三角形で 1 を書く。
				rhi::RenderingInfo pass1{};
				pass1.numColorAttachments = 1;
				pass1.colorAttachments[0] = { .texture = color, .action = rhi::RenderTargetAction::Clear_Store, .clearColor = kBlack };
				pass1.depthStencil.texture = depthStencil;
				pass1.depthStencil.depthAction = rhi::DepthStencilTargetAction::Clear_Store;
				pass1.depthStencil.stencilAction = rhi::DepthStencilTargetAction::Clear_Store;
				pass1.depthStencil.clearStencil = 0;
				ctx.BeginRendering(pass1);
				ctx.SetPipeline(writePso);
				ctx.SetStencilReference(1);
				ctx.Draw(3);
				ctx.EndRendering();

				// パス 2: ステンシルは読み取り専用でテストのみ。
				ctx.TextureLayoutBarrier({ .texture = depthStencil, .before = rhi::PipelineAccess::DsvWrite, .after = rhi::PipelineAccess::DsvRead });

				rhi::RenderingInfo pass2{};
				pass2.numColorAttachments = 1;
				pass2.colorAttachments[0] = { .texture = color, .action = rhi::RenderTargetAction::Load_Store };
				pass2.depthStencil.texture = depthStencil;
				pass2.depthStencil.depthAction = rhi::DepthStencilTargetAction::Load_Store;
				pass2.depthStencil.stencilAction = rhi::DepthStencilTargetAction::Load_Store;
				pass2.depthStencil.readOnly = true;
				ctx.BeginRendering(pass2);
				ctx.SetPipeline(testPso);
				ctx.SetStencilReference(1);
				GeomPush push{};
				push.pushColor[0] = push.pushColor[1] = push.pushColor[2] = push.pushColor[3] = 1.0f;
				ctx.SetPushConstants(push);
				ctx.Draw(3);
				ctx.EndRendering();

				ctx.TextureLayoutBarrier({ .texture = color, .before = rhi::PipelineAccess::Rtv, .after = rhi::PipelineAccess::CopySrc });
			});

		const TestImage image{ ReadbackRgba8(color) };
		// 三角形の内側(中心)は白、外側(角)は黒のまま。
		const uint8_t* center{ image.PixelAt(kSize / 2, kSize / 2) };
		EXPECT_EQ(center[0], 255u);
		EXPECT_EQ(center[1], 255u);
		EXPECT_EQ(center[2], 255u);
		const uint8_t* corner{ image.PixelAt(2, 2) };
		EXPECT_EQ(corner[0], 0u);
		EXPECT_EQ(corner[1], 0u);
		EXPECT_EQ(corner[2], 0u);
		const uint8_t* bottomRight{ image.PixelAt(kSize - 3, kSize - 3) };
		EXPECT_EQ(bottomRight[0], 0u);
		SaveArtifact(image, "stencil_mask.png");

		// ステンシルプレーンの SRV: 既定(深度)とは別 index で、同じ要求は同じ index(GetOrCreate)。
		const rhi::TextureViewDesc stencilView{ .aspect = rhi::TextureViewAspect::Stencil };
		const uint32_t depthSrv{ Device().GetSrvIndex(depthStencil) };
		const uint32_t stencilSrv{ Device().GetSrvIndex(depthStencil, stencilView) };
		EXPECT_NE(stencilSrv, rhi::InvalidBindlessIndex);
		EXPECT_NE(stencilSrv, depthSrv);
		EXPECT_EQ(Device().GetSrvIndex(depthStencil, stencilView), stencilSrv);
		// Depth アスペクトの明示は既定ビューにエイリアスされる。
		EXPECT_EQ(Device().GetSrvIndex(depthStencil, rhi::TextureViewDesc{ .aspect = rhi::TextureViewAspect::Depth }), depthSrv);

		Device().DestroyPipeline(writePso);
		Device().DestroyPipeline(testPso);
		Device().DestroyTexture(color);
		Device().DestroyTexture(depthStencil);
	}
}
