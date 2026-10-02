#include "GoldenTestCommon.h"
#include "../Shaders/Generated/GoldenShaders.h"
#include <ZnCore/Math/Color.h>
#include <ZnRhi/Rhi.h>
#include <cstddef>
#include <cstdint>
#include <vector>

// @thirdparty Begin - agfx
// レンダーパスのロード動作(CLEAR / LOAD / DONT_CARE)と、サブリソース(cube 面 / mip / 配列スライス)へのクリア・描画の
// テストは agfx の src/agfx/agfx_tests/tests/pass_actions_common.{h,cpp} / test_render_pass_action_{clear,load,dont_care}.cpp /
// subresource_common.{h,cpp} / test_render_pass_clear_{face,mip,slice}.cpp / test_render_to_texture_{face,mip,slice}.cpp と
// data/tests/golden を基に移植した。
// Copyright 2026 Amélie Heinrich
// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: Engine/Sources/RhiTests/Golden/LICENSE
namespace zen::test
{
	namespace
	{
		/** 詰めた RGBA8 画素列(行パディングなし)。 */
		using Pixels = std::vector<uint8_t>;

		// PassActions.slang の cbuffer PassActionPushConstants と一致。
		struct PassActionPush
		{
			float color[4]{};
			uint32_t fullscreen{ 0 };
			float depth{ 0.0f };
			uint32_t pad[2]{};
		};
		static_assert(sizeof(PassActionPush) == 32);

		/** 描画色 (255, 128, 0, 255)。 */
		constexpr GoldenRhiTest::Rgba8 kDrawRgba8{ 255, 128, 0, 255 };

		[[nodiscard]] PassActionPush DrawPush(bool fullscreen)
		{
			return PassActionPush{ .color = { 1.0f, 128.0f / 255.0f, 0.0f, 1.0f }, .fullscreen = fullscreen ? 1u : 0u };
		}

		[[nodiscard]] LinearColor ToLinear(const GoldenRhiTest::Rgba8& c)
		{
			return LinearColor{ c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, c.a / 255.0f };
		}

		/** fn(x, y, rgba) で各画素の 4 成分(uint32_t)を決め、下位 8 bit に切り詰めた画素列を作る。 */
		template<typename Fn>
		[[nodiscard]] Pixels MakePixels(uint32_t width, uint32_t height, Fn&& fn)
		{
			Pixels pixels(static_cast<size_t>(width) * height * 4);
			for (uint32_t y{ 0 }; y < height; ++y)
			{
				for (uint32_t x{ 0 }; x < width; ++x)
				{
					uint32_t rgba[4]{};
					fn(x, y, rgba);
					uint8_t* p{ pixels.data() + (static_cast<size_t>(y) * width + x) * 4 };
					for (uint32_t c{ 0 }; c < 4; ++c)
					{
						p[c] = static_cast<uint8_t>(rgba[c] & 0xFFu);
					}
				}
			}
			return pixels;
		}

		/** バイト列の完全一致(最初に食い違った画素を報告する)。 */
		[[nodiscard]] ::testing::AssertionResult SameBytes(const std::vector<uint8_t>& actual, const Pixels& expected)
		{
			if (actual.size() != expected.size())
			{
				return ::testing::AssertionFailure() << "サイズ " << actual.size() << " 期待 " << expected.size();
			}
			for (size_t i{ 0 }; i < actual.size(); ++i)
			{
				if (actual[i] != expected[i])
				{
					return ::testing::AssertionFailure() << "画素 " << i / 4 << " 成分 " << i % 4 << " = "
						<< static_cast<uint32_t>(actual[i]) << " 期待 " << static_cast<uint32_t>(expected[i]);
				}
			}
			return ::testing::AssertionSuccess();
		}

		// ---- render_pass_action_* ----
		constexpr uint32_t kPassActionSize{ 128 };
		constexpr uint32_t kPassActionCorner{ 16 };
		constexpr GoldenRhiTest::Rgba8 kPassActionClearRgba8{ 51, 102, 204, 255 };

		/** パス前の内容: (x, y, x^y, 255)。 */
		[[nodiscard]] Pixels PassActionSeed()
		{
			return MakePixels(kPassActionSize, kPassActionSize, [](uint32_t x, uint32_t y, uint32_t* c) { c[0] = x; c[1] = y; c[2] = x ^ y; c[3] = 255; });
		}

		// ---- render_pass_clear_* / render_to_texture_* ----
		constexpr GoldenRhiTest::Rgba8 kSubresourceClearRgba8{ 64, 153, 230, 255 };

		/** サブリソース (mip, layer) ごとに異なる初期値。 */
		[[nodiscard]] Pixels SubresourceSeed(uint32_t size, uint32_t mip, uint32_t layer)
		{
			return MakePixels(size, size, [mip, layer](uint32_t x, uint32_t y, uint32_t* c)
				{ c[0] = x * 3 + layer * 41; c[1] = y * 3 + mip * 97; c[2] = layer * 29 + mip * 53 + 7; c[3] = 255; });
		}
	}

	class GoldenRenderPassTest : public GoldenRhiTest
	{
	public:
		/**
		* 128x128 のターゲットへ (x, y, x^y) を書いてから action でパスを開き、描画色の三角形を 1 枚描いた画像を返す
		* (fullscreen = 全面を覆う三角形、そうでなければ中央の三角形)。
		*/
		[[nodiscard]] TestImage RenderPassAction(rhi::RenderTargetAction action, bool fullscreen)
		{
			const LinearColor clear{ ToLinear(kPassActionClearRgba8) };
			const rhi::TextureHandle target{ CreateTarget(kPassActionSize, kPassActionSize, rhi::TextureFormat::R8G8B8A8_Unorm, clear,
				rhi::TextureUsage::CopyDestination, u8"PassActionTarget") };
			const Pixels seed{ PassActionSeed() };
			UploadTexture(target, seed.data(), 0, 0, rhi::PipelineAccess::Undefined, rhi::PipelineAccess::Rtv);

			const rhi::PipelineHandle pso{ CreateColorPipeline(AsBytes(shaders::g_VsPassAction), AsBytes(shaders::g_PsPassAction), "PassActionPSO") };
			SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
				{
					rhi::RenderingInfo info{};
					info.numColorAttachments = 1;
					info.colorAttachments[0] = { .texture = target, .action = action, .clearColor = clear };
					ctx.BeginRendering(info);
					ctx.SetPipeline(pso);
					ctx.SetPushConstants(DrawPush(fullscreen));
					ctx.Draw(3);
					ctx.EndRendering();
					ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Rtv, .after = rhi::PipelineAccess::CopySrc });
				});

			TestImage image{ ReadbackRgba8(target) };
			Device().DestroyPipeline(pso);
			Device().DestroyTexture(target);
			return image;
		}
	};

	// CLEAR: 背景はクリア色、三角形は描画色。中央三角形の辺は画素中心から 0.021 px 以上離れているので厳密に比べる。
	TEST_F(GoldenRenderPassTest, RenderPassActionClear)
	{
		const TestImage image{ RenderPassAction(rhi::RenderTargetAction::Clear_Store, false) };
		EXPECT_TRUE(RegionIs(image, 0, 0, kPassActionCorner, kPassActionCorner, kPassActionClearRgba8, 0)) << "左上がクリア色でない";
		EXPECT_TRUE(MatchesGolden(image, "render_pass_action_clear.png"));
	}

	// LOAD: 背景はパス前の内容のまま、三角形は描画色。
	TEST_F(GoldenRenderPassTest, RenderPassActionLoad)
	{
		const TestImage image{ RenderPassAction(rhi::RenderTargetAction::Load_Store, false) };
		const Pixels seed{ PassActionSeed() };
		for (uint32_t y{ 0 }; y < kPassActionCorner; ++y)
		{
			for (uint32_t x{ 0 }; x < kPassActionCorner; ++x)
			{
				const uint8_t* p{ image.PixelAt(x, y) };
				const uint8_t* e{ seed.data() + (static_cast<size_t>(y) * kPassActionSize + x) * 4 };
				ASSERT_TRUE(p[0] == e[0] && p[1] == e[1] && p[2] == e[2] && p[3] == e[3]) << "左上 (" << x << "," << y << ") がパス前の内容でない";
			}
		}
		EXPECT_TRUE(MatchesGolden(image, "render_pass_action_load.png"));
	}

	// DONT_CARE(パス開始時の内容は未定義): 全面を覆う三角形を描き、全画素が描画色で保存されること。
	// 未描画の画素についても、パス前の内容が消えたことについても何も主張しない(API が約束しない挙動なので)。
	// Zen の DontLoad_Store は「旧内容を読まずに全上書きして保存」(D3D12 実装では何もしない)。
	TEST_F(GoldenRenderPassTest, RenderPassActionDontCare)
	{
		const TestImage image{ RenderPassAction(rhi::RenderTargetAction::DontLoad_Store, true) };
		EXPECT_TRUE(RegionIs(image, 0, 0, kPassActionSize, kPassActionSize, kDrawRgba8, 0)) << "全面を覆う描画の色が全画素に保存されていない";
		EXPECT_TRUE(MatchesGolden(image, "render_pass_action_dont_care.png"));
	}

	// サブリソース 1 枚だけをパスの対象にする: CLEAR だけ(描画なし)か、LOAD で中央三角形を描く。
	struct SubresourceCase
	{
		const char* golden;
		uint32_t size;        // mip0 の一辺
		uint16_t layers;      // 配列の層数(cube 面は 6 層の 2D 配列)
		uint8_t mips;
		uint32_t targetMip;
		uint32_t targetLayer;
		bool drawTriangle;    // false = CLEAR だけ / true = LOAD + 中央三角形
	};

	class GoldenRenderPassSubresourceTest : public GoldenRhiTest, public ::testing::WithParamInterface<SubresourceCase>
	{
	};

	TEST_P(GoldenRenderPassSubresourceTest, RenderToSubresource)
	{
		const SubresourceCase& param{ GetParam() };
		const LinearColor clear{ ToLinear(kSubresourceClearRgba8) };

		// Zen には cube の次元が無い(cube は SRV ビューの次元)。面は 6 層の 2D 配列の層として RTV で指す。
		rhi::TextureCreateDesc desc{};
		desc.width = param.size;
		desc.height = param.size;
		desc.depthOrArraySize = param.layers;
		desc.numMipLevels = param.mips;
		desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
		desc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::CopyDestination | rhi::TextureUsage::CopySource;
		desc.clearColor[0] = clear.GetR();
		desc.clearColor[1] = clear.GetG();
		desc.clearColor[2] = clear.GetB();
		desc.clearColor[3] = clear.GetA();
		desc.debugName = u8"PassSubresourceTarget";
		const rhi::TextureHandle target{ Device().CreateTexture(desc) };
		ASSERT_TRUE(target.IsValid());

		// 全サブリソースへ初期値(各サブリソース Undefined → CopyDst)。
		for (uint32_t mip{ 0 }; mip < param.mips; ++mip)
		{
			for (uint32_t layer{ 0 }; layer < param.layers; ++layer)
			{
				const Pixels seed{ SubresourceSeed(param.size >> mip, mip, layer) };
				UploadTexture(target, seed.data(), layer, mip, rhi::PipelineAccess::Undefined, rhi::PipelineAccess::CopyDst);
			}
		}

		const auto range = [](uint32_t mip, uint32_t layer)
			{
				return rhi::TextureSubresourceRange{ .baseMip = static_cast<uint8_t>(mip), .mipCount = 1,
					.firstSlice = static_cast<uint16_t>(layer), .sliceCount = 1 };
			};

		const rhi::PipelineHandle pso{ param.drawTriangle
			? CreateColorPipeline(AsBytes(shaders::g_VsPassAction), AsBytes(shaders::g_PsPassAction), "PassSubresourcePSO")
			: rhi::PipelineHandle{} };
		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::Rtv,
					.subresources = range(param.targetMip, param.targetLayer) });

				// ビューポート/シザーは BeginRendering が対象 mip の寸法に合わせる。
				rhi::RenderingInfo info{};
				info.numColorAttachments = 1;
				info.colorAttachments[0] = { .texture = target, .mipLevel = static_cast<uint8_t>(param.targetMip),
					.firstSlice = static_cast<uint16_t>(param.targetLayer), .sliceCount = 1,
					.action = param.drawTriangle ? rhi::RenderTargetAction::Load_Store : rhi::RenderTargetAction::Clear_Store, .clearColor = clear };
				ctx.BeginRendering(info);
				if (param.drawTriangle)
				{
					ctx.SetPipeline(pso);
					ctx.SetPushConstants(DrawPush(false));
					ctx.Draw(3);
				}
				ctx.EndRendering();

				std::vector<rhi::TextureBarrier> toCopy{};
				for (uint32_t mip{ 0 }; mip < param.mips; ++mip)
				{
					for (uint32_t layer{ 0 }; layer < param.layers; ++layer)
					{
						const bool isTarget{ mip == param.targetMip && layer == param.targetLayer };
						toCopy.push_back({ .texture = target, .before = isTarget ? rhi::PipelineAccess::Rtv : rhi::PipelineAccess::CopyDst,
							.after = rhi::PipelineAccess::CopySrc, .subresources = range(mip, layer) });
					}
				}
				ctx.TextureLayoutBarrier(toCopy);
			});

		for (uint32_t mip{ 0 }; mip < param.mips; ++mip)
		{
			const uint32_t size{ param.size >> mip };
			for (uint32_t layer{ 0 }; layer < param.layers; ++layer)
			{
				const std::vector<uint8_t> bytes{ ReadbackTextureBytes(target, layer, mip) };
				if (mip == param.targetMip && layer == param.targetLayer)
				{
					if (!param.drawTriangle)
					{
						const Pixels cleared{ MakePixels(size, size, [](uint32_t, uint32_t, uint32_t* c)
							{ c[0] = kSubresourceClearRgba8.r; c[1] = kSubresourceClearRgba8.g; c[2] = kSubresourceClearRgba8.b; c[3] = kSubresourceClearRgba8.a; }) };
						EXPECT_TRUE(SameBytes(bytes, cleared)) << "対象のサブリソースがクリア色でない";
					}
					// 描画したサブリソースの三角形の縁はラスタライザ次第なので、期待は golden だけ(64x64 では辺と画素中心の
					// 最小距離が 0.007 px と小さいが、まず厳密に比べる)。
					EXPECT_TRUE(MatchesGolden(TestImage{ .width = size, .height = size, .rgba = bytes }, param.golden));
				}
				else
				{
					EXPECT_TRUE(SameBytes(bytes, SubresourceSeed(size, mip, layer))) << "対象外のサブリソース (mip " << mip << ", layer " << layer << ") が壊れた";
				}
			}
		}

		if (pso.IsValid())
		{
			Device().DestroyPipeline(pso);
		}
		Device().DestroyTexture(target);
	}

	INSTANTIATE_TEST_SUITE_P(Subresources, GoldenRenderPassSubresourceTest, ::testing::Values(
		SubresourceCase{ "render_pass_clear_face.png", 64, 6, 1, 0, 3, false },
		SubresourceCase{ "render_pass_clear_mip.png", 128, 1, 2, 1, 0, false },
		SubresourceCase{ "render_pass_clear_slice.png", 64, 4, 1, 0, 2, false },
		SubresourceCase{ "render_to_texture_face.png", 64, 6, 1, 0, 3, true },
		SubresourceCase{ "render_to_texture_mip.png", 128, 1, 2, 1, 0, true },
		SubresourceCase{ "render_to_texture_slice.png", 64, 4, 1, 0, 2, true }),
		[](const ::testing::TestParamInfo<SubresourceCase>& info) { return GoldenCaseName(info.param.golden); });
}
// @thirdparty End - agfx
