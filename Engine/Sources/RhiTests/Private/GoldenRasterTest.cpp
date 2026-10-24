#include "GoldenTestCommon.h"
#include "../Shaders/Generated/GoldenShaders.h"
#include <ZnCore/Math/Color.h>
#include <ZnRhi/Rhi.h>
#include <cstdint>

// @thirdparty Begin - agfx
// ラスタ基本のテスト(三角形・巻き順・カリング・wireframe・線・点・インデックス描画 u32/u16/線・discard・push 定数・
// シザー・ビューポート・描画パラメータ)は agfx の src/agfx/agfx_tests/tests/ raster_common.{h,cpp} /
// test_draw_triangle.cpp / test_draw_winding.cpp / test_pipeline_cull_mode.cpp / test_draw_wireframe.cpp /
// test_draw_lines.cpp / test_draw_lines_indexed.cpp / test_draw_points.cpp / test_draw_indexed.cpp /
// test_draw_indexed_u16.cpp / test_draw_fragment_discard.cpp / test_draw_push_constants.cpp / test_scissor_rect.cpp /
// test_viewport.cpp / test_draw_parameters.cpp と data/tests/golden を基に移植した。
// Copyright 2026 Amélie Heinrich
// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: Engine/Sources/RhiTests/Golden/LICENSE
namespace zen::test
{
	namespace
	{
		constexpr uint32_t kSize{ 128 };

		// Raster.slang の cbuffer RasterPush と一致。
		struct RasterPush
		{
			float color[4]{ 1.0f, 1.0f, 1.0f, 1.0f };
			float discardX{ 2.0f };       // 補間した NDC x がこれより大きい画素を捨てる(2 = 捨てない)
			uint32_t useVertexColor{ 1 }; // 1 = 頂点色 / 0 = color
			uint32_t pad[2]{};
		};
		static_assert(sizeof(RasterPush) == 32);

		// RasterIndexed.slang の cbuffer RasterIndexedPush と一致。
		struct RasterIndexedPush
		{
			uint32_t vertices{ 0 };
			uint32_t pad[3]{};
		};
		static_assert(sizeof(RasterIndexedPush) == 16);

		// RasterParams.slang の cbuffer RasterParamsPush と一致。
		struct RasterParamsPush
		{
			uint32_t vertices{ 0 };
			uint32_t instanceColors{ 0 };
			float instanceSpacing{ 0.45f };
			uint32_t pad{ 0 };
		};
		static_assert(sizeof(RasterParamsPush) == 16);

		// インデックス描画の頂点(stride 32)。
		struct IndexedVertex
		{
			float position[2];
			float padding[2];
			float color[4];
		};
		static_assert(sizeof(IndexedVertex) == 32);

		// 左下 赤 / 右下 緑 / 右上 青 / 左上 黄 の四角形。
		constexpr IndexedVertex kIndexedVertices[4]{
			{ { -0.8f, -0.8f }, { 0.0f, 0.0f }, { 1.0f, 0.0f, 0.0f, 1.0f } },
			{ {  0.8f, -0.8f }, { 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f, 1.0f } },
			{ {  0.8f,  0.8f }, { 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f, 1.0f } },
			{ { -0.8f,  0.8f }, { 0.0f, 0.0f }, { 1.0f, 1.0f, 0.0f, 1.0f } },
		};

		/** RGB のどれかが 0 より大きい画素の数(アルファは見ない)。 */
		[[nodiscard]] uint32_t CountLitPixels(const TestImage& image)
		{
			uint32_t count{ 0 };
			for (uint32_t y{ 0 }; y < image.height; ++y)
			{
				for (uint32_t x{ 0 }; x < image.width; ++x)
				{
					const uint8_t* p{ image.PixelAt(x, y) };
					if (p[0] > 0 || p[1] > 0 || p[2] > 0)
					{
						++count;
					}
				}
			}
			return count;
		}

		/** RGBA が (r, g, b, a) と厳密に等しい画素の数。 */
		[[nodiscard]] uint32_t CountExactPixels(const TestImage& image, uint8_t r, uint8_t g, uint8_t b, uint8_t a)
		{
			uint32_t count{ 0 };
			for (uint32_t y{ 0 }; y < image.height; ++y)
			{
				for (uint32_t x{ 0 }; x < image.width; ++x)
				{
					const uint8_t* p{ image.PixelAt(x, y) };
					if (p[0] == r && p[1] == g && p[2] == b && p[3] == a)
					{
						++count;
					}
				}
			}
			return count;
		}

		/** 単一 RGBA8 ターゲット・深度なし・ブレンドなしの PSO 記述。 */
		[[nodiscard]] rhi::GraphicsPipelineDesc RasterPipelineDesc(zen::Span<const std::byte> vertexShader, zen::Span<const std::byte> pixelShader,
			rhi::PrimitiveTopology topology, rhi::CullMode cullMode, bool frontCounterClockwise, bool wireframe)
		{
			rhi::GraphicsPipelineDesc desc{};
			desc.vertexShader = vertexShader;
			desc.pixelShader = pixelShader;
			desc.topology = topology;
			// RasterDesc の既定 cullMode は Back なので、None も含めて常に明示する。
			desc.raster.cullMode = cullMode;
			desc.raster.frontCounterClockwise = frontCounterClockwise;
			desc.raster.wireframe = wireframe;
			desc.numColorTargets = 1;
			desc.colorFormats[0] = rhi::TextureFormat::R8G8B8A8_Unorm;
			desc.debugName = u8"RasterPSO";
			return desc;
		}
	}

	class GoldenRasterTest : public GoldenRhiTest
	{
	public:
		/**
		* (0,0,0,1) でクリアした 128x128 の RGBA8 へ desc の PSO で描いた画像を返す。
		* draw(ctx) は BeginRendering と SetPipeline の後に呼ばれる(ビューポート/シザーは全域に設定済み)。
		*/
		template<typename DrawFn>
		[[nodiscard]] TestImage Render(const rhi::GraphicsPipelineDesc& desc, DrawFn&& draw)
		{
			const LinearColor clear{ 0.0f, 0.0f, 0.0f, 1.0f };
			const rhi::TextureHandle target{ CreateTarget(kSize, kSize, rhi::TextureFormat::R8G8B8A8_Unorm, clear, rhi::TextureUsage::None, u8"RasterTarget") };
			const rhi::PipelineHandle pipeline{ Device().CreateGraphicsPipeline(desc) };

			SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
				{
					ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::Rtv });
					rhi::RenderingInfo info{};
					info.numColorAttachments = 1;
					info.colorAttachments[0] = { .texture = target, .action = rhi::RenderTargetAction::Clear_Store, .clearColor = clear };
					ctx.BeginRendering(info);
					ctx.SetPipeline(pipeline);
					draw(ctx);
					ctx.EndRendering();
					ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Rtv, .after = rhi::PipelineAccess::CopySrc });
				});

			TestImage image{ ReadbackRgba8(target) };
			Device().DestroyPipeline(pipeline);
			Device().DestroyTexture(target);
			return image;
		}

		/** 中央の三角形(Raster.slang の VsRasterTriangle)を描く。setState(ctx) でビューポート/シザーを変える。 */
		template<typename StateFn>
		[[nodiscard]] TestImage RenderTriangle(StateFn&& setState)
		{
			const rhi::GraphicsPipelineDesc desc{ RasterPipelineDesc(AsBytes(shaders::g_VsRasterTriangle), AsBytes(shaders::g_PsRasterTriangle),
				rhi::PrimitiveTopology::TriangleList, rhi::CullMode::None, true, false) };
			return Render(desc, [&](rhi::CommandContext& ctx)
				{
					setState(ctx);
					ctx.Draw(3);
				});
		}

		/** kIndexedVertices をインデックス描画する(indices は u16 か u32 の配列)。 */
		[[nodiscard]] TestImage RenderIndexed(rhi::PrimitiveTopology topology, const void* indices, uint64_t indicesBytes, rhi::IndexFormat format,
			uint32_t indexCount)
		{
			const rhi::BufferHandle vertexBuffer{ CreateUploadBuffer(kIndexedVertices, sizeof(kIndexedVertices), rhi::BufferUsage::ShaderResource,
				u8"RasterIndexedVB") };
			const rhi::BufferHandle indexBuffer{ CreateUploadBuffer(indices, indicesBytes, rhi::BufferUsage::Index, u8"RasterIndexedIB") };
			const RasterIndexedPush push{ .vertices = Device().GetSrvIndex(vertexBuffer) };
			const rhi::GraphicsPipelineDesc desc{ RasterPipelineDesc(AsBytes(shaders::g_VsRasterIndexed), AsBytes(shaders::g_PsRasterIndexed),
				topology, rhi::CullMode::None, true, false) };
			const TestImage image{ Render(desc, [&](rhi::CommandContext& ctx)
				{
					ctx.SetPushConstants(push);
					ctx.SetIndexBuffer(Device().GetGpuAddress(indexBuffer), indicesBytes, format);
					ctx.DrawIndexed(indexCount);
				}) };
			Device().DestroyBuffer(indexBuffer);
			Device().DestroyBuffer(vertexBuffer);
			return image;
		}
	};

	//------------------------------------------------------------------
	// 中央の三角形: 全域 / ビューポート / シザー
	//------------------------------------------------------------------

	// 頂点色(上 赤 / 右下 緑 / 左下 青)の補間。
	TEST_F(GoldenRasterTest, DrawTriangle)
	{
		const TestImage image{ RenderTriangle([](rhi::CommandContext&) {}) };
		EXPECT_TRUE(MatchesGolden(image, "draw_triangle.png"));
	}

	// ビューポートを右下 1/4(左上原点で x=64, y=64, 64x64)にすると三角形がそこへ縮んで入る。シザーは全開。
	TEST_F(GoldenRasterTest, Viewport)
	{
		const TestImage image{ RenderTriangle([](rhi::CommandContext& ctx)
			{
				ctx.SetViewport({ .x = 64.0f, .y = 64.0f, .width = 64.0f, .height = 64.0f, .minDepth = 0.0f, .maxDepth = 1.0f });
				ctx.SetScissorRect({ .left = 0, .top = 0, .right = static_cast<int32_t>(kSize), .bottom = static_cast<int32_t>(kSize) });
			}) };
		EXPECT_TRUE(MatchesGolden(image, "viewport.png"));
	}

	// シザー x=24, y=40, 64x64 の外は描かれない(ビューポートは全域のまま)。
	TEST_F(GoldenRasterTest, ScissorRect)
	{
		const TestImage image{ RenderTriangle([](rhi::CommandContext& ctx)
			{
				ctx.SetScissorRect({ .left = 24, .top = 40, .right = 24 + 64, .bottom = 40 + 64 });
			}) };
		EXPECT_TRUE(MatchesGolden(image, "scissor_rect.png"));
	}

	//------------------------------------------------------------------
	// 2 三角形(左 = 反時計回り、右 = 時計回り)のラスタ状態
	//------------------------------------------------------------------

	/** golden 以外の点灯画素数の検査。 */
	enum class LitCheck : uint8_t
	{
		None,
		Greater, // CountLitPixels > litCount
		Equal,   // CountLitPixels == litCount
	};

	struct RasterCase
	{
		const char* golden{ nullptr };
		rhi::PrimitiveTopology topology{ rhi::PrimitiveTopology::TriangleList };
		rhi::CullMode cullMode{ rhi::CullMode::None };
		bool frontCounterClockwise{ true };
		bool wireframe{ false };
		RasterPush push{};
		LitCheck litCheck{ LitCheck::None };
		uint32_t litCount{ 0 };
	};

	class GoldenRasterStateTest : public GoldenRasterTest, public ::testing::WithParamInterface<RasterCase>
	{
	};

	// 線・点・wireframe は既定の aliased 規則(AntialiasedLineEnable=FALSE / 1 画素点)を前提にした golden。
	TEST_P(GoldenRasterStateTest, Draw)
	{
		const RasterCase& param{ GetParam() };
		const rhi::GraphicsPipelineDesc desc{ RasterPipelineDesc(AsBytes(shaders::g_VsRaster), AsBytes(shaders::g_PsRaster),
			param.topology, param.cullMode, param.frontCounterClockwise, param.wireframe) };
		const TestImage image{ Render(desc, [&](rhi::CommandContext& ctx)
			{
				ctx.SetPushConstants(param.push);
				ctx.Draw(6);
			}) };
		EXPECT_TRUE(MatchesGolden(image, param.golden));

		const uint32_t lit{ CountLitPixels(image) };
		switch (param.litCheck)
		{
		case LitCheck::Greater:
			EXPECT_GT(lit, param.litCount);
			break;
		case LitCheck::Equal:
			EXPECT_EQ(lit, param.litCount);
			break;
		case LitCheck::None:
			break;
		}
	}

	INSTANTIATE_TEST_SUITE_P(RasterStates, GoldenRasterStateTest, ::testing::Values(
		// カリング: None は両方、Back は表(反時計回り)の左だけ、Front は裏の右だけが残る。
		RasterCase{ .golden = "pipeline_cull_mode_none.png", .cullMode = rhi::CullMode::None },
		RasterCase{ .golden = "pipeline_cull_mode_back.png", .cullMode = rhi::CullMode::Back },
		RasterCase{ .golden = "pipeline_cull_mode_front.png", .cullMode = rhi::CullMode::Front },
		// 巻き順: 表を反時計回り / 時計回りにして Back カリング。
		RasterCase{ .golden = "draw_ccw.png", .cullMode = rhi::CullMode::Back, .frontCounterClockwise = true },
		RasterCase{ .golden = "draw_cw.png", .cullMode = rhi::CullMode::Back, .frontCounterClockwise = false },
		// wireframe(辺だけ)。golden の点灯は 512。
		RasterCase{ .golden = "draw_wireframe.png", .wireframe = true, .litCheck = LitCheck::Greater, .litCount = 300 },
		// LineList: 0-1, 2-3, 4-5 の 3 本。golden の点灯は 255。
		RasterCase{ .golden = "draw_lines.png", .topology = rhi::PrimitiveTopology::LineList, .litCheck = LitCheck::Greater, .litCount = 150 },
		// PointList: 6 頂点がそれぞれ 1 画素。
		RasterCase{ .golden = "draw_points.png", .topology = rhi::PrimitiveTopology::PointList, .litCheck = LitCheck::Equal, .litCount = 6 },
		// discard: NDC x > 0.5(画素 96 以降)を捨てる → 右三角形の右端が欠ける。
		RasterCase{ .golden = "draw_fragment_discard.png", .push = { .discardX = 0.5f } },
		// push 定数の単色 (0.25, 0.75, 0.5) で両三角形を塗る。
		RasterCase{ .golden = "draw_push_constants.png", .push = { .color = { 0.25f, 0.75f, 0.5f, 1.0f }, .useVertexColor = 0 } }),
		[](const ::testing::TestParamInfo<RasterCase>& info) { return GoldenCaseName(info.param.golden); });

	//------------------------------------------------------------------
	// インデックス描画
	//------------------------------------------------------------------

	// u32 インデックスで四角形(2 三角形)。
	TEST_F(GoldenRasterTest, DrawIndexed)
	{
		const uint32_t indices[6]{ 0, 1, 2, 0, 2, 3 };
		const TestImage image{ RenderIndexed(rhi::PrimitiveTopology::TriangleList, indices, sizeof(indices), rhi::IndexFormat::Uint32, 6) };
		EXPECT_TRUE(MatchesGolden(image, "draw_indexed.png"));
	}

	// u16 インデックスでも同じ画像(golden を u32 と共有)。
	TEST_F(GoldenRasterTest, DrawIndexedU16)
	{
		const uint16_t indices[6]{ 0, 1, 2, 0, 2, 3 };
		const TestImage image{ RenderIndexed(rhi::PrimitiveTopology::TriangleList, indices, sizeof(indices), rhi::IndexFormat::Uint16, 6) };
		EXPECT_TRUE(MatchesGolden(image, "draw_indexed.png"));
	}

	// LineList のインデックス描画: 枠 4 本 + 対角 2 本。golden の点灯は 612。
	TEST_F(GoldenRasterTest, DrawLinesIndexed)
	{
		const uint32_t indices[12]{ 0, 1, 1, 2, 2, 3, 3, 0, 0, 2, 1, 3 };
		const TestImage image{ RenderIndexed(rhi::PrimitiveTopology::LineList, indices, sizeof(indices), rhi::IndexFormat::Uint32, 12) };
		EXPECT_TRUE(MatchesGolden(image, "draw_lines_indexed.png"));
		EXPECT_GT(CountLitPixels(image), 400u);
	}

	//------------------------------------------------------------------
	// 描画パラメータ
	//------------------------------------------------------------------

	// DrawIndexed(indexCount=3, instanceCount=2, firstIndex=3, vertexOffset=0, firstInstance=3)。
	// firstIndex を無視すると縮退した頂点 0 だけを描いて何も出ず、instanceCount を超えて描くと緑(instance 2)が出る。
	// SV_InstanceID は firstInstance に関係なく 0 起点なので、instance 0 = 赤(中央)、1 = 青(右へ 0.45)。
	TEST_F(GoldenRasterTest, DrawParameters)
	{
		struct ParamsVertex
		{
			float position[2];
			float padding[2];
		};
		static_assert(sizeof(ParamsVertex) == 16);
		const ParamsVertex vertices[8]{
			{ { 0.0f, 0.0f }, { 0.0f, 0.0f } }, { { 0.0f, 0.0f }, { 0.0f, 0.0f } }, { { 0.0f, 0.0f }, { 0.0f, 0.0f } },
			{ { 0.0f, 0.0f }, { 0.0f, 0.0f } }, { { 0.0f, 0.0f }, { 0.0f, 0.0f } }, // 0..4 縮退点
			{ { -0.15f, -0.2f }, { 0.0f, 0.0f } }, { { 0.15f, -0.2f }, { 0.0f, 0.0f } }, { { 0.0f, 0.2f }, { 0.0f, 0.0f } }, // 5..7 本物
		};
		const uint32_t indices[6]{ 0, 0, 0, 5, 6, 7 };
		const float instanceColors[4][4]{
			{ 1.0f, 0.0f, 0.0f, 1.0f }, // instance 0 赤
			{ 0.0f, 0.0f, 1.0f, 1.0f }, // instance 1 青
			{ 0.0f, 1.0f, 0.0f, 1.0f }, // instance 2 緑: 出てはいけない
			{ 1.0f, 1.0f, 0.0f, 1.0f }, // instance 3 黄: 未使用
		};

		const rhi::BufferHandle vertexBuffer{ CreateUploadBuffer(vertices, sizeof(vertices), rhi::BufferUsage::ShaderResource, u8"RasterParamsVB") };
		const rhi::BufferHandle colorBuffer{ CreateUploadBuffer(instanceColors, sizeof(instanceColors), rhi::BufferUsage::ShaderResource, u8"RasterParamsColors") };
		const rhi::BufferHandle indexBuffer{ CreateUploadBuffer(indices, sizeof(indices), rhi::BufferUsage::Index, u8"RasterParamsIB") };
		const RasterParamsPush push{ .vertices = Device().GetSrvIndex(vertexBuffer), .instanceColors = Device().GetSrvIndex(colorBuffer) };
		const rhi::GraphicsPipelineDesc desc{ RasterPipelineDesc(AsBytes(shaders::g_VsRasterParams), AsBytes(shaders::g_PsRasterParams),
			rhi::PrimitiveTopology::TriangleList, rhi::CullMode::None, true, false) };

		const TestImage image{ Render(desc, [&](rhi::CommandContext& ctx)
			{
				ctx.SetPushConstants(push);
				ctx.SetIndexBuffer(Device().GetGpuAddress(indexBuffer), sizeof(indices), rhi::IndexFormat::Uint32);
				ctx.DrawIndexed(3, 2, 3, 0, 3);
			}) };
		EXPECT_TRUE(MatchesGolden(image, "draw_parameters.png"));
		EXPECT_GE(CountExactPixels(image, 255, 0, 0, 255), 80u);
		EXPECT_GE(CountExactPixels(image, 0, 0, 255, 255), 80u);
		EXPECT_EQ(CountExactPixels(image, 0, 255, 0, 255), 0u);

		Device().DestroyBuffer(indexBuffer);
		Device().DestroyBuffer(colorBuffer);
		Device().DestroyBuffer(vertexBuffer);
	}
}
// @thirdparty End - agfx
