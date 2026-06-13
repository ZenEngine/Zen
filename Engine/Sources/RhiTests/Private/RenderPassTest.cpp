#include "RhiTestFixture.h"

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
}
