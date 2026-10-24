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

		[[nodiscard]] uint8_t ToByte(float value)
		{
			const float clamped{ value < 0.0f ? 0.0f : (value > 1.0f ? 1.0f : value) };
			return static_cast<uint8_t>(clamped * 255.0f + 0.5f);
		}

		struct GeomPush
		{
			uint32_t vbIndex{ 0 };
			uint32_t vbOffset{ 0 };
			uint32_t _pad0[2]{};
			float pushColor[4]{};
			uint32_t discardWidth{ 0 };
		};
	}

	// レンダーパスでクリアした色がリードバックで一致すること(+PNG保存)。
	TEST_F(RhiTest, RenderPassClearSolidColor)
	{
		const LinearColor clearColor{ 0.39f, 0.58f, 0.93f, 1.0f };
		const rhi::TextureHandle target{ CreateColorTarget(kSize, clearColor, "ClearTarget") };
		ASSERT_TRUE(target.IsValid());

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::Rtv });
				rhi::RenderingInfo info{};
				info.numColorAttachments = 1;
				info.colorAttachments[0] = { .texture = target, .action = rhi::RenderTargetAction::Clear_Store, .clearColor = clearColor };
				ctx.BeginRendering(info);
				ctx.EndRendering();
				ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Rtv, .after = rhi::PipelineAccess::CopySrc });
			});

		const TestImage image{ ReadbackRgba8(target) };
		const uint8_t r{ ToByte(clearColor.GetR()) };
		const uint8_t g{ ToByte(clearColor.GetG()) };
		const uint8_t b{ ToByte(clearColor.GetB()) };
		const uint32_t coords[][2]{ {0,0}, {kSize-1,0}, {0,kSize-1}, {kSize-1,kSize-1}, {kSize/2,kSize/2} };
		for (const auto& c : coords)
		{
			const uint8_t* p{ image.PixelAt(c[0], c[1]) };
			EXPECT_NEAR(p[0], r, 1);
			EXPECT_NEAR(p[1], g, 1);
			EXPECT_NEAR(p[2], b, 1);
			EXPECT_EQ(p[3], 255u);
		}
		SaveArtifact(image, "clear_solid.png");

		Device().DestroyTexture(target);
	}

	// 2枚のMRTを別色でクリアし、それぞれ正しい色になること(+PNG保存)。
	TEST_F(RhiTest, RenderPassClearMultipleTargets)
	{
		const LinearColor colorA{ 1.0f, 0.0f, 0.0f, 1.0f };
		const LinearColor colorB{ 0.0f, 1.0f, 0.0f, 1.0f };
		const rhi::TextureHandle targetA{ CreateColorTarget(kSize, colorA, "MrtA") };
		const rhi::TextureHandle targetB{ CreateColorTarget(kSize, colorB, "MrtB") };

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				const rhi::TextureBarrier toRtv[]{
					{ .texture = targetA, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::Rtv },
					{ .texture = targetB, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::Rtv } };
				ctx.TextureLayoutBarrier(toRtv);

				rhi::RenderingInfo info{};
				info.numColorAttachments = 2;
				info.colorAttachments[0] = { .texture = targetA, .action = rhi::RenderTargetAction::Clear_Store, .clearColor = colorA };
				info.colorAttachments[1] = { .texture = targetB, .action = rhi::RenderTargetAction::Clear_Store, .clearColor = colorB };
				ctx.BeginRendering(info);
				ctx.EndRendering();

				const rhi::TextureBarrier toCopy[]{
					{ .texture = targetA, .before = rhi::PipelineAccess::Rtv, .after = rhi::PipelineAccess::CopySrc },
					{ .texture = targetB, .before = rhi::PipelineAccess::Rtv, .after = rhi::PipelineAccess::CopySrc } };
				ctx.TextureLayoutBarrier(toCopy);
			});

		const TestImage imageA{ ReadbackRgba8(targetA) };
		const TestImage imageB{ ReadbackRgba8(targetB) };
		EXPECT_EQ(imageA.PixelAt(kSize / 2, kSize / 2)[0], 255u);
		EXPECT_EQ(imageB.PixelAt(kSize / 2, kSize / 2)[1], 255u);
		SaveArtifact(imageA, "clear_mrt_a.png");
		SaveArtifact(imageB, "clear_mrt_b.png");

		Device().DestroyTexture(targetA);
		Device().DestroyTexture(targetB);
	}

	TEST_F(RhiTest, DrawWritesDifferentColorsToMultipleRenderTargets)
	{
		const LinearColor clearColor{ 0.0f, 0.0f, 0.0f, 1.0f };
		const rhi::TextureHandle targetA{ CreateColorTarget(kSize, clearColor, "MrtDrawA") };
		const rhi::TextureHandle targetB{ CreateColorTarget(kSize, clearColor, "MrtDrawB") };
		ASSERT_TRUE(targetA.IsValid());
		ASSERT_TRUE(targetB.IsValid());

		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = AsBytes(shaders::g_VsFullscreenGeom);
		desc.pixelShader = AsBytes(shaders::g_PsMrt);
		desc.topology = rhi::PrimitiveTopology::TriangleList;
		desc.raster.cullMode = rhi::CullMode::None;
		desc.numColorTargets = 2;
		desc.colorFormats[0] = rhi::TextureFormat::R8G8B8A8_Unorm;
		desc.colorFormats[1] = rhi::TextureFormat::R8G8B8A8_Unorm;
		desc.debugName = u8"MrtDrawPSO";
		const rhi::PipelineHandle pso{ Device().CreateGraphicsPipeline(desc) };
		ASSERT_TRUE(pso.IsValid());

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				const rhi::TextureBarrier toRtv[]{
					{ .texture = targetA, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::Rtv },
					{ .texture = targetB, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::Rtv } };
				ctx.TextureLayoutBarrier(toRtv);

				rhi::RenderingInfo info{};
				info.numColorAttachments = 2;
				info.colorAttachments[0] = { .texture = targetA, .action = rhi::RenderTargetAction::Clear_Store, .clearColor = clearColor };
				info.colorAttachments[1] = { .texture = targetB, .action = rhi::RenderTargetAction::Clear_Store, .clearColor = clearColor };
				ctx.BeginRendering(info);
				ctx.SetPipeline(pso);
				ctx.Draw(3);
				ctx.EndRendering();

				const rhi::TextureBarrier toCopy[]{
					{ .texture = targetA, .before = rhi::PipelineAccess::Rtv, .after = rhi::PipelineAccess::CopySrc },
					{ .texture = targetB, .before = rhi::PipelineAccess::Rtv, .after = rhi::PipelineAccess::CopySrc } };
				ctx.TextureLayoutBarrier(toCopy);
			});

		const TestImage imageA{ ReadbackRgba8(targetA) };
		const TestImage imageB{ ReadbackRgba8(targetB) };
		const uint8_t* centerA{ imageA.PixelAt(kSize / 2, kSize / 2) };
		const uint8_t* centerB{ imageB.PixelAt(kSize / 2, kSize / 2) };
		EXPECT_NEAR(centerA[0], 255, 1);
		EXPECT_EQ(centerA[1], 0u);
		EXPECT_EQ(centerA[2], 0u);
		EXPECT_EQ(centerA[3], 255u);
		EXPECT_EQ(centerB[0], 0u);
		EXPECT_EQ(centerB[1], 0u);
		EXPECT_NEAR(centerB[2], 255, 1);
		EXPECT_EQ(centerB[3], 255u);
		SaveArtifact(imageA, "draw_mrt_a.png");
		SaveArtifact(imageB, "draw_mrt_b.png");

		Device().DestroyPipeline(pso);
		Device().DestroyTexture(targetA);
		Device().DestroyTexture(targetB);
	}

	TEST_F(RhiTest, DepthStencilRejectsFartherFragmentWhileWritingColor)
	{
		const LinearColor black{ 0.0f, 0.0f, 0.0f, 1.0f };
		const rhi::TextureHandle target{ CreateColorTarget(kSize, black, "DepthColor") };
		ASSERT_TRUE(target.IsValid());

		rhi::TextureCreateDesc depthDesc{};
		depthDesc.width = kSize;
		depthDesc.height = kSize;
		depthDesc.format = rhi::TextureFormat::D32_Float;
		depthDesc.usage = rhi::TextureUsage::DepthStencil;
		depthDesc.clearDepth = 0.0f;
		depthDesc.debugName = u8"DepthBuffer";
		const rhi::TextureHandle depth{ Device().CreateTexture(depthDesc) };
		ASSERT_TRUE(depth.IsValid());

		rhi::GraphicsPipelineDesc desc{};
		desc.pixelShader = AsBytes(shaders::g_PsPushColor);
		desc.topology = rhi::PrimitiveTopology::TriangleList;
		desc.raster.cullMode = rhi::CullMode::None;
		desc.depthStencil.depthTestEnable = true;
		desc.depthStencil.depthWriteEnable = true;
		desc.depthStencil.depthCompareOp = rhi::CompareOp::Greater;
		desc.numColorTargets = 1;
		desc.colorFormats[0] = rhi::TextureFormat::R8G8B8A8_Unorm;
		desc.depthFormat = rhi::TextureFormat::D32_Float;

		desc.vertexShader = AsBytes(shaders::g_VsFullscreenNear);
		desc.debugName = u8"DepthNearPSO";
		const rhi::PipelineHandle nearPso{ Device().CreateGraphicsPipeline(desc) };
		ASSERT_TRUE(nearPso.IsValid());

		desc.vertexShader = AsBytes(shaders::g_VsFullscreenFar);
		desc.debugName = u8"DepthFarPSO";
		const rhi::PipelineHandle farPso{ Device().CreateGraphicsPipeline(desc) };
		ASSERT_TRUE(farPso.IsValid());

		GeomPush red{};
		red.pushColor[0] = 1.0f;
		red.pushColor[3] = 1.0f;
		GeomPush blue{};
		blue.pushColor[2] = 1.0f;
		blue.pushColor[3] = 1.0f;

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				const rhi::TextureBarrier toDraw[]{
					{ .texture = target, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::Rtv },
					{ .texture = depth, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::DsvWrite } };
				ctx.TextureLayoutBarrier(toDraw);

				rhi::RenderingInfo info{};
				info.numColorAttachments = 1;
				info.colorAttachments[0] = { .texture = target, .action = rhi::RenderTargetAction::Clear_Store, .clearColor = black };
				info.depthStencil = { .texture = depth, .depthAction = rhi::DepthStencilTargetAction::Clear_Store, .clearDepth = 0.0f };
				ctx.BeginRendering(info);
				ctx.SetPipeline(nearPso);
				ctx.SetPushConstants(red);
				ctx.Draw(3);
				ctx.SetPipeline(farPso);
				ctx.SetPushConstants(blue);
				ctx.Draw(3);
				ctx.EndRendering();

				const rhi::TextureBarrier afterDraw[]{
					{ .texture = target, .before = rhi::PipelineAccess::Rtv, .after = rhi::PipelineAccess::CopySrc },
					{ .texture = depth, .before = rhi::PipelineAccess::DsvWrite, .after = rhi::PipelineAccess::DsvRead } };
				ctx.TextureLayoutBarrier(afterDraw);
			});

		const TestImage image{ ReadbackRgba8(target) };
		const uint8_t* center{ image.PixelAt(kSize / 2, kSize / 2) };
		EXPECT_NEAR(center[0], 255, 1);
		EXPECT_EQ(center[1], 0u);
		EXPECT_EQ(center[2], 0u);
		SaveArtifact(image, "depth_reject_far.png");

		Device().DestroyPipeline(farPso);
		Device().DestroyPipeline(nearPso);
		Device().DestroyTexture(depth);
		Device().DestroyTexture(target);
	}

	TEST_F(RhiTest, RenderPassLoadStorePreservesExistingPixels)
	{
		const LinearColor redClear{ 1.0f, 0.0f, 0.0f, 1.0f };
		const rhi::TextureHandle target{ CreateColorTarget(kSize, redClear, "LoadStore") };
		ASSERT_TRUE(target.IsValid());
		const rhi::PipelineHandle pso{ CreateColorPipeline(AsBytes(shaders::g_VsFullscreenGeom), AsBytes(shaders::g_PsPushColor), "LoadStorePSO") };
		ASSERT_TRUE(pso.IsValid());

		GeomPush green{};
		green.pushColor[1] = 1.0f;
		green.pushColor[3] = 1.0f;

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::Rtv });

				rhi::RenderingInfo clearInfo{};
				clearInfo.numColorAttachments = 1;
				clearInfo.colorAttachments[0] = { .texture = target, .action = rhi::RenderTargetAction::Clear_Store, .clearColor = redClear };
				ctx.BeginRendering(clearInfo);
				ctx.EndRendering();

				rhi::RenderingInfo loadInfo{};
				loadInfo.numColorAttachments = 1;
				loadInfo.colorAttachments[0] = { .texture = target, .action = rhi::RenderTargetAction::Load_Store };
				ctx.BeginRendering(loadInfo);
				ctx.SetScissorRect(rhi::ScissorRect{ static_cast<int32_t>(kSize / 2), 0, static_cast<int32_t>(kSize), static_cast<int32_t>(kSize) });
				ctx.SetPipeline(pso);
				ctx.SetPushConstants(green);
				ctx.Draw(3);
				ctx.EndRendering();

				ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Rtv, .after = rhi::PipelineAccess::CopySrc });
			});

		const TestImage image{ ReadbackRgba8(target) };
		const uint8_t* left{ image.PixelAt(kSize / 4, kSize / 2) };
		const uint8_t* right{ image.PixelAt(kSize * 3 / 4, kSize / 2) };
		EXPECT_NEAR(left[0], 255, 1);
		EXPECT_EQ(left[1], 0u);
		EXPECT_EQ(left[2], 0u);
		EXPECT_EQ(right[0], 0u);
		EXPECT_NEAR(right[1], 255, 1);
		EXPECT_EQ(right[2], 0u);
		SaveArtifact(image, "load_store_preserve.png");

		Device().DestroyPipeline(pso);
		Device().DestroyTexture(target);
	}

	TEST_F(RhiTest, MultipleRenderTargetsUseIndependentBlendState)
	{
		const LinearColor blue{ 0.0f, 0.0f, 1.0f, 1.0f };
		const rhi::TextureHandle targetA{ CreateColorTarget(kSize, blue, "MrtBlendA") };
		const rhi::TextureHandle targetB{ CreateColorTarget(kSize, blue, "MrtBlendB") };
		ASSERT_TRUE(targetA.IsValid());
		ASSERT_TRUE(targetB.IsValid());

		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = AsBytes(shaders::g_VsFullscreenGeom);
		desc.pixelShader = AsBytes(shaders::g_PsMrtAlpha);
		desc.topology = rhi::PrimitiveTopology::TriangleList;
		desc.raster.cullMode = rhi::CullMode::None;
		desc.numColorTargets = 2;
		desc.colorFormats[0] = rhi::TextureFormat::R8G8B8A8_Unorm;
		desc.colorFormats[1] = rhi::TextureFormat::R8G8B8A8_Unorm;
		desc.blend[0] = { .blendEnable = true,
			.srcColor = rhi::BlendFactor::SrcAlpha, .dstColor = rhi::BlendFactor::InvSrcAlpha, .colorOp = rhi::BlendOp::Add,
			.srcAlpha = rhi::BlendFactor::One, .dstAlpha = rhi::BlendFactor::InvSrcAlpha, .alphaOp = rhi::BlendOp::Add, .writeMask = 0xF };
		desc.debugName = u8"MrtIndependentBlendPSO";
		const rhi::PipelineHandle pso{ Device().CreateGraphicsPipeline(desc) };
		ASSERT_TRUE(pso.IsValid());

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				const rhi::TextureBarrier toRtv[]{
					{ .texture = targetA, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::Rtv },
					{ .texture = targetB, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::Rtv } };
				ctx.TextureLayoutBarrier(toRtv);

				rhi::RenderingInfo info{};
				info.numColorAttachments = 2;
				info.colorAttachments[0] = { .texture = targetA, .action = rhi::RenderTargetAction::Clear_Store, .clearColor = blue };
				info.colorAttachments[1] = { .texture = targetB, .action = rhi::RenderTargetAction::Clear_Store, .clearColor = blue };
				ctx.BeginRendering(info);
				ctx.SetPipeline(pso);
				ctx.Draw(3);
				ctx.EndRendering();

				const rhi::TextureBarrier toCopy[]{
					{ .texture = targetA, .before = rhi::PipelineAccess::Rtv, .after = rhi::PipelineAccess::CopySrc },
					{ .texture = targetB, .before = rhi::PipelineAccess::Rtv, .after = rhi::PipelineAccess::CopySrc } };
				ctx.TextureLayoutBarrier(toCopy);
			});

		const TestImage imageA{ ReadbackRgba8(targetA) };
		const TestImage imageB{ ReadbackRgba8(targetB) };
		const uint8_t* blended{ imageA.PixelAt(kSize / 2, kSize / 2) };
		const uint8_t* unblended{ imageB.PixelAt(kSize / 2, kSize / 2) };
		EXPECT_NEAR(blended[0], 128, 4);
		EXPECT_LT(blended[1], 8u);
		EXPECT_NEAR(blended[2], 128, 4);
		EXPECT_NEAR(unblended[0], 255, 1);
		EXPECT_EQ(unblended[1], 0u);
		EXPECT_EQ(unblended[2], 0u);
		SaveArtifact(imageA, "mrt_blend_a.png");
		SaveArtifact(imageB, "mrt_blend_b.png");

		Device().DestroyPipeline(pso);
		Device().DestroyTexture(targetA);
		Device().DestroyTexture(targetB);
	}

	TEST_F(RhiTest, RenderPassCanDrawToMipLevel)
	{
		const LinearColor black{ 0.0f, 0.0f, 0.0f, 1.0f };
		rhi::TextureCreateDesc desc{};
		desc.width = kSize;
		desc.height = kSize;
		desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
		desc.numMipLevels = 2;
		desc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::CopySource;
		desc.clearColor[3] = 1.0f;
		desc.debugName = u8"MipRenderTarget";
		const rhi::TextureHandle target{ Device().CreateTexture(desc) };
		ASSERT_TRUE(target.IsValid());
		const rhi::PipelineHandle pso{ CreateColorPipeline(AsBytes(shaders::g_VsFullscreenGeom), AsBytes(shaders::g_PsPushColor), "MipDrawPSO") };
		ASSERT_TRUE(pso.IsValid());

		GeomPush green{};
		green.pushColor[1] = 1.0f;
		green.pushColor[3] = 1.0f;

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::Rtv });

				rhi::RenderingInfo info{};
				info.numColorAttachments = 1;
				info.colorAttachments[0] = { .texture = target, .mipLevel = 1, .action = rhi::RenderTargetAction::Clear_Store, .clearColor = black };
				ctx.BeginRendering(info);
				ctx.SetPipeline(pso);
				ctx.SetPushConstants(green);
				ctx.Draw(3);
				ctx.EndRendering();

				ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Rtv, .after = rhi::PipelineAccess::CopySrc });
			});

		const TestImage mip0{ ReadbackRgba8(target, 0, 0) };
		const TestImage mip1{ ReadbackRgba8(target, 0, 1) };
		EXPECT_EQ(mip1.width, kSize / 2);
		EXPECT_EQ(mip1.height, kSize / 2);
		EXPECT_EQ(mip0.PixelAt(kSize / 2, kSize / 2)[0], 0u);
		EXPECT_NEAR(mip1.PixelAt(mip1.width / 2, mip1.height / 2)[1], 255, 1);
		SaveArtifact(mip1, "draw_mip1.png");

		Device().DestroyPipeline(pso);
		Device().DestroyTexture(target);
	}
}
