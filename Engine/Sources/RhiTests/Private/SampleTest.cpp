#include "RhiTestFixture.h"
#include "../Shaders/Generated/TestShaders.h"
#include <cstdint>
#include <ZnCore/Math/Color.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnRhi/RhiFwd.h>
#include "TestImage.h"
#include <cstring>

namespace zen::test
{
	namespace
	{
		constexpr uint32_t kOut{ 256 };
		const LinearColor kBlack{ 0.0f, 0.0f, 0.0f, 1.0f };

		struct SamplePush { uint32_t texIndex{ 0 }; uint32_t samplerSelect{ 0 }; };

		// 2x2の4色(左上赤・右上緑・左下青・右下白)テクスチャを作成。
		[[nodiscard]] rhi::TextureHandle Create2x2(RhiTest& test, rhi::Device& device)
		{
			const uint8_t pixels[2][2][4]{
				{ { 255, 0, 0, 255 }, { 0, 255, 0, 255 } },
				{ { 0, 0, 255, 255 }, { 255, 255, 255, 255 } } };

			rhi::TextureCreateDesc desc{};
			desc.width = 2; desc.height = 2;
			desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
			desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
			desc.debugName = u8"Sample2x2";
			const rhi::TextureHandle tex{ device.CreateTexture(desc) };

			const rhi::TextureUploadLayout layout{ device.GetTextureUploadLayout(tex, 0) };
			const rhi::BufferHandle staging{ device.CreateBuffer({ .sizeInBytes = layout.totalBytes,
				.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"Sample2x2Staging" }) };
			uint8_t* mapped{ static_cast<uint8_t*>(device.GetMappedAddress(staging)) };
			for (uint32_t row{ 0 }; row < 2; ++row)
			{
				std::memcpy(mapped + row * layout.rowPitchInBytes, pixels[row], 2 * 4);
			}
			test.SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
				{
					ctx.TextureLayoutBarrier({ .texture = tex, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::CopyDst });
					ctx.CopyBufferToTexture(tex, 0, 0, staging, 0);
					ctx.TextureLayoutBarrier({ .texture = tex, .before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::SrvPixel });
				});
			device.DestroyBuffer(staging);
			return tex;
		}

		[[nodiscard]] TestImage SampleToImage(RhiTest& test, rhi::Device& device, rhi::PipelineHandle pso, const SamplePush& push)
		{
			const rhi::TextureHandle out{ test.CreateColorTarget(kOut, kBlack, "SampleOut") };
			test.SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
				{
					ctx.TextureLayoutBarrier({ .texture = out, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::Rtv });
					rhi::RenderingInfo info{};
					info.numColorAttachments = 1;
					info.colorAttachments[0] = { .texture = out, .action = rhi::RenderTargetAction::Clear_Store, .clearColor = kBlack };
					ctx.BeginRendering(info);
					ctx.SetPipeline(pso);
					ctx.SetPushConstants(push);
					ctx.Draw(3);
					ctx.EndRendering();
					ctx.TextureLayoutBarrier({ .texture = out, .before = rhi::PipelineAccess::Rtv, .after = rhi::PipelineAccess::CopySrc });
				});
			TestImage image{ test.ReadbackRgba8(out) };
			device.DestroyTexture(out);
			return image;
		}
	}

	// bindless SRV + 静的サンプラー(LinearClamp)で2x2を拡大サンプル。象限中心はテクセル中心に一致。
	TEST_F(RhiTest, SampleTexture2D)
	{
		const rhi::TextureHandle tex{ Create2x2(*this, Device()) };
		const rhi::PipelineHandle pso{ CreateColorPipeline(AsBytes(shaders::g_VsFullscreen), AsBytes(shaders::g_PsSample2D), "Sample2DPSO") };

		const TestImage image{ SampleToImage(*this, Device(), pso, { Device().GetSrvIndex(tex), 0 }) };
		const auto check = [&](uint32_t x, uint32_t y, uint8_t r, uint8_t g, uint8_t b)
		{
			const uint8_t* p{ image.PixelAt(x, y) };
			EXPECT_NEAR(p[0], r, 2); EXPECT_NEAR(p[1], g, 2); EXPECT_NEAR(p[2], b, 2);
		};
		check(kOut / 4, kOut / 4, 255, 0, 0);
		check(kOut * 3 / 4, kOut / 4, 0, 255, 0);
		check(kOut / 4, kOut * 3 / 4, 0, 0, 255);
		check(kOut * 3 / 4, kOut * 3 / 4, 255, 255, 255);
		SaveArtifact(image, "sample_2d_linear.png");

		Device().DestroyTexture(tex);
		Device().DestroyPipeline(pso);
	}

	// 同じテクスチャをPointClamp(s0)でサンプル。境界がくっきり分かれる(中間グレーが出ない)。
	TEST_F(RhiTest, SamplerFilterPoint)
	{
		const rhi::TextureHandle tex{ Create2x2(*this, Device()) };
		const rhi::PipelineHandle pso{ CreateColorPipeline(AsBytes(shaders::g_VsFullscreen), AsBytes(shaders::g_PsSample2D), "PointPSO") };

		const TestImage image{ SampleToImage(*this, Device(), pso, { Device().GetSrvIndex(tex), 1 }) };
		// 境界の少し内側(左上象限の端)は純色のまま(Pointなのでブレンドなし)。
		const uint8_t* p{ image.PixelAt(kOut / 2 - 4, kOut / 2 - 4) };
		EXPECT_EQ(p[0], 255u); EXPECT_EQ(p[1], 0u); EXPECT_EQ(p[2], 0u);
		SaveArtifact(image, "sampler_point.png");

		Device().DestroyTexture(tex);
		Device().DestroyPipeline(pso);
	}

	// LinearWrap(s3)でUVを2倍にしてサンプル → タイリングされる(4象限パターンが2x2に繰り返す)。
	TEST_F(RhiTest, SamplerAddressWrap)
	{
		const rhi::TextureHandle tex{ Create2x2(*this, Device()) };
		const rhi::PipelineHandle pso{ CreateColorPipeline(AsBytes(shaders::g_VsFullscreen), AsBytes(shaders::g_PsSample2D), "WrapPSO") };

		const TestImage image{ SampleToImage(*this, Device(), pso, { Device().GetSrvIndex(tex), 2 }) };
		// UV2倍 → 出力を4分割した各ブロックの左上が赤になる(タイリング)。
		// 左上ブロック(0..1/4)の中の左上象限中心 ~ (1/8, 1/8) は赤。
		const uint8_t* p{ image.PixelAt(kOut / 8, kOut / 8) };
		EXPECT_GT(p[0], 200u);
		// 右上ブロックの左上象限中心 ~ (5/8, 1/8) も赤(繰り返し)。
		const uint8_t* q{ image.PixelAt(kOut * 5 / 8, kOut / 8) };
		EXPECT_GT(q[0], 200u);
		SaveArtifact(image, "sampler_wrap.png");

		Device().DestroyTexture(tex);
		Device().DestroyPipeline(pso);
	}

	// 動的サンプラ(Device::CreateSampler → bindless サンプラヒープ index)。Point+Clamp と Point+Wrap を
	// 同じシェーダ(UV 2 倍)でサンプルし、アドレスモードの差が出力に出ることで「index が実際にその
	// サンプラを指している」ことを確認する。
	TEST_F(RhiTest, DynamicSamplerAddressModes)
	{
		const rhi::TextureHandle tex{ Create2x2(*this, Device()) };
		const rhi::PipelineHandle pso{ CreateColorPipeline(AsBytes(shaders::g_VsFullscreen), AsBytes(shaders::g_PsSample2DHeapSampler), "HeapSamplerPSO") };

		const rhi::SamplerHandle clamp{ Device().CreateSampler({
			.minFilter = rhi::SamplerFilter::Point, .magFilter = rhi::SamplerFilter::Point, .mipFilter = rhi::SamplerFilter::Point,
			.addressU = rhi::SamplerAddressMode::Clamp, .addressV = rhi::SamplerAddressMode::Clamp, .addressW = rhi::SamplerAddressMode::Clamp,
			.debugName = u8"PointClamp" }) };
		const rhi::SamplerHandle wrap{ Device().CreateSampler({
			.minFilter = rhi::SamplerFilter::Point, .magFilter = rhi::SamplerFilter::Point, .mipFilter = rhi::SamplerFilter::Point,
			.addressU = rhi::SamplerAddressMode::Wrap, .addressV = rhi::SamplerAddressMode::Wrap, .addressW = rhi::SamplerAddressMode::Wrap }) };
		ASSERT_TRUE(clamp.IsValid());
		ASSERT_TRUE(wrap.IsValid());
		EXPECT_NE(Device().GetSamplerIndex(clamp), Device().GetSamplerIndex(wrap));
		EXPECT_EQ(Device().GetSamplerDesc(wrap).addressU, rhi::SamplerAddressMode::Wrap);

		// Clamp: UV 2 倍なので右半分/下半分は端テクセルへ張り付く → (3/4, 1/8) は右上テクセル=緑、(3/4, 7/8) は白。
		// (v=1/4 は 2 倍で 0.5 = テクセル境界に乗り Point で下段を拾うため、境界から離れた 1/8, 7/8 で見る)
		const TestImage clampImage{ SampleToImage(*this, Device(), pso, { Device().GetSrvIndex(tex), Device().GetSamplerIndex(clamp) }) };
		{
			const uint8_t* p{ clampImage.PixelAt(kOut * 3 / 4, kOut / 8) };
			EXPECT_EQ(p[0], 0u); EXPECT_EQ(p[1], 255u); EXPECT_EQ(p[2], 0u);
			const uint8_t* q{ clampImage.PixelAt(kOut * 3 / 4, kOut * 7 / 8) };
			EXPECT_EQ(q[0], 255u); EXPECT_EQ(q[1], 255u); EXPECT_EQ(q[2], 255u);
			const uint8_t* r{ clampImage.PixelAt(kOut / 8, kOut / 8) };
			EXPECT_EQ(r[0], 255u); EXPECT_EQ(r[1], 0u); // 左上は赤
		}
		SaveArtifact(clampImage, "sampler_dynamic_clamp.png");

		// Wrap: 4 象限パターンが 2x2 に繰り返す → (5/8, 1/8) も赤。
		const TestImage wrapImage{ SampleToImage(*this, Device(), pso, { Device().GetSrvIndex(tex), Device().GetSamplerIndex(wrap) }) };
		{
			const uint8_t* p{ wrapImage.PixelAt(kOut * 5 / 8, kOut / 8) };
			EXPECT_EQ(p[0], 255u); EXPECT_EQ(p[1], 0u); EXPECT_EQ(p[2], 0u);
			const uint8_t* q{ wrapImage.PixelAt(kOut * 7 / 8, kOut * 7 / 8) };
			EXPECT_EQ(q[0], 255u); EXPECT_EQ(q[1], 255u); EXPECT_EQ(q[2], 255u);
		}
		SaveArtifact(wrapImage, "sampler_dynamic_wrap.png");

		Device().DestroySampler(clamp);
		Device().DestroySampler(wrap);
		Device().DestroyTexture(tex);
		Device().DestroyPipeline(pso);
	}

	// TextureViewDesc 駆動の SRV(GetOrCreate + 正規化)。キューブビューでの実サンプルまで検証する。
	TEST_F(RhiTest, SampleTextureCubeView)
	{
		constexpr uint32_t kFace{ 8 };

		// Compute.slang の Push(b0)と一致させること。
		struct CubeFillPush
		{
			uint32_t uavIndex{ 0 };
			uint32_t srvIndex{ 0 };
			uint32_t width{ 0 };
			uint32_t height{ 0 };
			uint32_t arrayLayer{ 0 };
			uint32_t addValue{ 0 };
		};

		// 6 スライスの 2D 配列を作り、各面へ face 番号の色(r = (face+1)/8)を compute で書く。
		rhi::TextureCreateDesc desc{};
		desc.width = kFace;
		desc.height = kFace;
		desc.depthOrArraySize = 6;
		desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
		desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		desc.debugName = u8"CubeViewTex";
		const rhi::TextureHandle tex{ Device().CreateTexture(desc) };
		const rhi::PipelineHandle fill{ Device().CreateComputePipeline(
			{ .computeShader = AsBytes(shaders::g_CsWriteCubeFaces), .debugName = u8"CubeFillPSO" }) };

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.TextureLayoutBarrier({ .texture = tex, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::UavCompute });
				CubeFillPush push{};
				push.uavIndex = Device().GetUavIndex(tex);
				push.width = kFace;
				push.height = kFace;
				ctx.SetPipeline(fill);
				ctx.SetPushConstants(push);
				ctx.Dispatch(1, 1, 6);
				ctx.TextureLayoutBarrier({ .texture = tex, .before = rhi::PipelineAccess::UavCompute, .after = rhi::PipelineAccess::SrvPixel });
			});

		// 正規化: TextureViewDesc{} と「明示 2DArray 全範囲」は既定 index にエイリアスされる(重複ディスクリプタ無し)。
		const uint32_t defaultSrv{ Device().GetSrvIndex(tex) };
		EXPECT_EQ(Device().GetSrvIndex(tex, rhi::TextureViewDesc{}), defaultSrv);
		EXPECT_EQ(Device().GetSrvIndex(tex,
			rhi::TextureViewDesc{ .dimension = rhi::TextureViewDimension::Texture2DArray }), defaultSrv);

		// キューブビューは別 index で、同じ要求は同一 index(GetOrCreate)。
		const rhi::TextureViewDesc cubeView{ .dimension = rhi::TextureViewDimension::TextureCube };
		const uint32_t cubeSrv{ Device().GetSrvIndex(tex, cubeView) };
		EXPECT_NE(cubeSrv, defaultSrv);
		EXPECT_EQ(Device().GetSrvIndex(tex, cubeView), cubeSrv);

		// 実サンプル: 画面を 6 縦帯に割り、各帯が ±X/±Y/±Z 方向 = 対応する面色になる。
		const rhi::PipelineHandle pso{ CreateColorPipeline(
			AsBytes(shaders::g_VsFullscreen), AsBytes(shaders::g_PsSampleCube), "CubePSO") };
		const TestImage image{ SampleToImage(*this, Device(), pso, { cubeSrv, 0 }) };
		for (uint32_t face{ 0 }; face < 6; ++face)
		{
			const uint8_t expected{ static_cast<uint8_t>((face + 1) * 255 / 8) };
			const uint8_t* p{ image.PixelAt(kOut * (2 * face + 1) / 12, kOut / 2) };
			EXPECT_NEAR(p[0], expected, 3) << "face " << face;
			EXPECT_LT(p[1], 8u);
		}
		SaveArtifact(image, "sample_cube_view.png");

		Device().DestroyTexture(tex);
		Device().DestroyPipeline(fill);
		Device().DestroyPipeline(pso);
	}
}
