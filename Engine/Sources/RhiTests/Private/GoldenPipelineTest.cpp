#include "GoldenTestCommon.h"
#include "../Shaders/Generated/GoldenShaders.h"
#include <ZnCore/Math/Color.h>
#include <ZnRhi/Rhi.h>
#include <cstdint>
#include <string>

// @thirdparty Begin - agfx
// PSO の種類ごとの描画(VS+PS / VS のみ / MS+PS / MS のみ / AS+MS+PS / AS+MS のみ)のテストは agfx の
// src/agfx/agfx_tests/tests/pipeline_cache_common.{h,cpp} / test_pipeline_cache_{vs_ps,vs_only,mesh_ps,mesh_only,task_mesh_ps,task_mesh_only}.cpp
// と data/tests/golden を基に移植した。
// Copyright 2026 Amélie Heinrich
// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: Engine/Sources/RhiTests/Golden/LICENSE
//
// 元テストは「PSO A で描く → キャッシュ blob を取って A を破棄 → blob から作った PSO B で Load して描き足す」。
// Zen の RHI には PSO キャッシュ API が無いので blob の往復は移植せず、同じ desc で PSO を作り直して描き足す
// (= 2 回目のパスが Load で前のサブミットの内容を残すことと、PS 無し・カラー 0 枚の深度のみ PSO の経路を確かめる)。
namespace zen::test
{
	namespace
	{
		constexpr uint32_t kSize{ 128 };
		constexpr uint32_t kGroupSize{ 8 };

		// 判定箱(8x8、左上 = 下の座標)。三角形の辺から十分離れている(元テストの値)。
		constexpr uint32_t kLeftX{ 28 };
		constexpr uint32_t kLeftY{ 92 };
		constexpr uint32_t kRightX{ 92 };
		constexpr uint32_t kRightY{ 92 };
		constexpr uint32_t kBackgroundX{ 60 };
		constexpr uint32_t kBackgroundY{ 2 };
		constexpr uint32_t kBox{ 8 };

		// 色版。
		const LinearColor kClearColor{ 0.05f, 0.05f, 0.05f, 1.0f };
		constexpr float kTintA[4]{ 0.8f, 0.2f, 0.2f, 1.0f };
		constexpr float kTintB[4]{ 0.2f, 0.3f, 0.9f, 1.0f };

		// 深度のみ版。
		constexpr float kFarDepth{ 0.75f };
		constexpr float kDepthA{ 0.25f };
		constexpr float kDepthB{ 0.35f };

		/** 幾何を作るステージの組。 */
		enum class GeometryStages : uint8_t
		{
			Vertex,
			Mesh,
			TaskMesh,
		};

		// Pipeline.slang の cbuffer PipelinePush と一致。
		struct PipelinePush
		{
			float tint[4]{ 1.0f, 1.0f, 1.0f, 1.0f };
			uint32_t halfIndex{ 0 };
			float depthValue{ 0.0f };
			uint32_t sourceSrv{ 0 };
			uint32_t destinationUav{ 0 };
			uint32_t width{ kSize };
			uint32_t height{ kSize };
			uint32_t pad0{ 0 };
			uint32_t pad1{ 0 };
		};
		static_assert(sizeof(PipelinePush) == 48);

		[[nodiscard]] PipelinePush MakePush(const float (&tint)[4], uint32_t halfIndex, float depthValue)
		{
			PipelinePush push{};
			for (uint32_t i{ 0 }; i < 4; ++i)
			{
				push.tint[i] = tint[i];
			}
			push.halfIndex = halfIndex;
			push.depthValue = depthValue;
			return push;
		}

		/** RGBA32F 画像の矩形 [x, x+box) × [y, y+box) の R が expected と完全一致するか(深度は float のまま書かれる)。 */
		[[nodiscard]] ::testing::AssertionResult DepthRegionIs(const TestImageF& image, uint32_t x0, uint32_t y0, uint32_t box, float expected)
		{
			for (uint32_t y{ y0 }; y < y0 + box; ++y)
			{
				for (uint32_t x{ x0 }; x < x0 + box; ++x)
				{
					const float value{ image.PixelAt(x, y)[0] };
					if (value != expected)
					{
						return ::testing::AssertionFailure() << "(" << x << "," << y << ") の深度 = " << value << " 期待 " << expected;
					}
				}
			}
			return ::testing::AssertionSuccess();
		}

		struct PipelineCase
		{
			GeometryStages stages;
			const char* golden;
			const char* name; // テストのケース名(golden のファイル名は元テストのまま。キャッシュは名乗らない)
		};
	}

	class GoldenPipelineTest : public GoldenRhiTest
	{
	public:
		/** 色版(PS あり)/ 深度のみ版(PS 無し・カラー 0 枚・D32)の PSO を作る。 */
		[[nodiscard]] rhi::PipelineHandle CreatePipeline(GeometryStages stages, bool depthOnly)
		{
			rhi::DepthStencilDesc depthStencil{};
			if (depthOnly)
			{
				depthStencil.depthTestEnable = true;
				depthStencil.depthWriteEnable = true;
				depthStencil.depthCompareOp = rhi::CompareOp::Always;
			}
			const uint32_t numColorTargets{ depthOnly ? 0u : 1u };
			const rhi::TextureFormat depthFormat{ depthOnly ? rhi::TextureFormat::D32_Float : rhi::TextureFormat::Undefined };
			const Span<const std::byte> pixelShader{ depthOnly ? Span<const std::byte>{} : AsBytes(shaders::g_PsPipelineTint) };

			if (stages == GeometryStages::Vertex)
			{
				rhi::GraphicsPipelineDesc desc{};
				desc.vertexShader = AsBytes(shaders::g_VsPipelineHalf);
				desc.pixelShader = pixelShader;
				desc.raster.cullMode = rhi::CullMode::None;
				desc.depthStencil = depthStencil;
				desc.numColorTargets = numColorTargets;
				desc.colorFormats[0] = depthOnly ? rhi::TextureFormat::Undefined : rhi::TextureFormat::R8G8B8A8_Unorm;
				desc.depthFormat = depthFormat;
				desc.debugName = u8"PipelineVertexPSO";
				return Device().CreateGraphicsPipeline(desc);
			}

			rhi::MeshPipelineDesc desc{};
			if (stages == GeometryStages::TaskMesh)
			{
				desc.amplificationShader = AsBytes(shaders::g_AsPipelineHalf);
				desc.meshShader = AsBytes(shaders::g_MsPipelineHalfPayload);
			}
			else
			{
				desc.meshShader = AsBytes(shaders::g_MsPipelineHalf);
			}
			desc.pixelShader = pixelShader;
			desc.raster.cullMode = rhi::CullMode::None;
			desc.depthStencil = depthStencil;
			desc.numColorTargets = numColorTargets;
			desc.colorFormats[0] = depthOnly ? rhi::TextureFormat::Undefined : rhi::TextureFormat::R8G8B8A8_Unorm;
			desc.depthFormat = depthFormat;
			desc.debugName = u8"PipelineMeshPSO";
			return Device().CreateMeshPipeline(desc);
		}

		static void DrawHalf(rhi::CommandContext& ctx, GeometryStages stages)
		{
			if (stages == GeometryStages::Vertex)
			{
				ctx.Draw(3);
			}
			else
			{
				ctx.DispatchMesh(1, 1, 1);
			}
		}

		/** 色版: PSO A で左三角形(クリア付き)→ A を破棄 → 同じ desc の PSO B で右三角形を Load で描き足す。 */
		[[nodiscard]] TestImage RenderColor(GeometryStages stages)
		{
			const rhi::TextureHandle target{ CreateTarget(kSize, kSize, rhi::TextureFormat::R8G8B8A8_Unorm, kClearColor, rhi::TextureUsage::None, u8"PipelineColorTarget") };

			const rhi::PipelineHandle pipelineA{ CreatePipeline(stages, false) };
			const PipelinePush pushA{ MakePush(kTintA, 0, 0.0f) };
			SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
				{
					ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::Rtv });
					rhi::RenderingInfo info{};
					info.numColorAttachments = 1;
					info.colorAttachments[0] = { .texture = target, .action = rhi::RenderTargetAction::Clear_Store, .clearColor = kClearColor };
					ctx.BeginRendering(info);
					ctx.SetPipeline(pipelineA);
					ctx.SetPushConstants(pushA);
					DrawHalf(ctx, stages);
					ctx.EndRendering();
				});
			Device().DestroyPipeline(pipelineA);

			const rhi::PipelineHandle pipelineB{ CreatePipeline(stages, false) };
			const PipelinePush pushB{ MakePush(kTintB, 1, 0.0f) };
			SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
				{
					rhi::RenderingInfo info{};
					info.numColorAttachments = 1;
					info.colorAttachments[0] = { .texture = target, .action = rhi::RenderTargetAction::Load_Store };
					ctx.BeginRendering(info);
					ctx.SetPipeline(pipelineB);
					ctx.SetPushConstants(pushB);
					DrawHalf(ctx, stages);
					ctx.EndRendering();
					ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Rtv, .after = rhi::PipelineAccess::CopySrc });
				});
			Device().DestroyPipeline(pipelineB);

			TestImage image{ ReadbackRgba8(target) };
			Device().DestroyTexture(target);
			return image;
		}

		/**
		* 深度のみ版: 深度 0.75 でクリア → PSO A で左三角形を z = 0.25 → A を破棄 → PSO B で右三角形を z = 0.35(Load)。
		* 深度は D32 を R32_FLOAT の SRV で読むコンピュートで RGBA32F の RGB へ写して返す。
		*/
		[[nodiscard]] TestImageF RenderDepthOnly(GeometryStages stages)
		{
			const rhi::TextureHandle depth{ CreateDepthTarget(kSize, kSize, rhi::TextureFormat::D32_Float, kFarDepth, rhi::TextureUsage::ShaderResource, u8"PipelineDepth") };

			const rhi::PipelineHandle pipelineA{ CreatePipeline(stages, true) };
			const PipelinePush pushA{ MakePush(kTintA, 0, kDepthA) };
			SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
				{
					ctx.TextureLayoutBarrier({ .texture = depth, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::DsvWrite });
					rhi::RenderingInfo info{};
					info.depthStencil = { .texture = depth, .depthAction = rhi::DepthStencilTargetAction::Clear_Store, .clearDepth = kFarDepth };
					ctx.BeginRendering(info);
					ctx.SetPipeline(pipelineA);
					ctx.SetPushConstants(pushA);
					DrawHalf(ctx, stages);
					ctx.EndRendering();
				});
			Device().DestroyPipeline(pipelineA);

			rhi::TextureCreateDesc destDesc{};
			destDesc.width = kSize;
			destDesc.height = kSize;
			destDesc.format = rhi::TextureFormat::R32G32B32A32_Float;
			destDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::CopySource;
			destDesc.debugName = u8"PipelineDepthAsColor";
			const rhi::TextureHandle dest{ Device().CreateTexture(destDesc) };
			const rhi::PipelineHandle copyPso{ Device().CreateComputePipeline({ .computeShader = AsBytes(shaders::g_CsPipelineDepthToFloat4), .debugName = u8"PipelineDepthToFloat4PSO" }) };

			const rhi::PipelineHandle pipelineB{ CreatePipeline(stages, true) };
			const PipelinePush pushB{ MakePush(kTintB, 1, kDepthB) };
			PipelinePush copyPush{};
			copyPush.sourceSrv = Device().GetSrvIndex(depth);
			copyPush.destinationUav = Device().GetUavIndex(dest);
			SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
				{
					rhi::RenderingInfo info{};
					info.depthStencil = { .texture = depth, .depthAction = rhi::DepthStencilTargetAction::Load_Store };
					ctx.BeginRendering(info);
					ctx.SetPipeline(pipelineB);
					ctx.SetPushConstants(pushB);
					DrawHalf(ctx, stages);
					ctx.EndRendering();

					const rhi::TextureBarrier toCompute[]{
						{ .texture = depth, .before = rhi::PipelineAccess::DsvWrite, .after = rhi::PipelineAccess::SrvCompute },
						{ .texture = dest, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::UavCompute } };
					ctx.TextureLayoutBarrier(toCompute);
					ctx.SetPipeline(copyPso);
					ctx.SetPushConstants(copyPush);
					ctx.Dispatch((kSize + kGroupSize - 1) / kGroupSize, (kSize + kGroupSize - 1) / kGroupSize);
					ctx.TextureLayoutBarrier({ .texture = dest, .before = rhi::PipelineAccess::UavCompute, .after = rhi::PipelineAccess::CopySrc });
				});
			Device().DestroyPipeline(pipelineB);

			TestImageF image{ ReadbackFloat4(dest) };
			Device().DestroyPipeline(copyPso);
			Device().DestroyTexture(dest);
			Device().DestroyTexture(depth);
			return image;
		}
	};

	class GoldenPipelineColorTest : public GoldenPipelineTest, public ::testing::WithParamInterface<PipelineCase>
	{
	};

	// PS あり: 左 = tint A (204,51,51)、右 = tint B (51,76,229)、背景 = クリア色 (13,13,13)。
	// tint B の 0.3 / 0.9 は x*255 がちょうど .5(76.5 / 229.5)で、丸めの向きが GPU で 1 違いうる(golden = 切り下げ)。
	// golden 比較の既定許容 1 で吸収する。
	TEST_P(GoldenPipelineColorTest, Draw)
	{
		const PipelineCase& param{ GetParam() };
		const TestImage image{ RenderColor(param.stages) };
		EXPECT_TRUE(RegionIs(image, kLeftX, kLeftY, kLeftX + kBox, kLeftY + kBox, { 204, 51, 51, 255 }, 2)) << "PSO A の左三角形";
		EXPECT_TRUE(RegionIs(image, kRightX, kRightY, kRightX + kBox, kRightY + kBox, { 51, 76, 229, 255 }, 2)) << "作り直した PSO B の右三角形";
		EXPECT_TRUE(RegionIs(image, kBackgroundX, kBackgroundY, kBackgroundX + kBox, kBackgroundY + kBox, { 13, 13, 13, 255 }, 2)) << "背景はクリア色のまま";
		EXPECT_TRUE(MatchesGolden(image, param.golden));
	}

	INSTANTIATE_TEST_SUITE_P(Stages, GoldenPipelineColorTest, ::testing::Values(
		PipelineCase{ GeometryStages::Vertex, "pipeline_cache_vs_ps.png", "VertexPixel" },
		PipelineCase{ GeometryStages::Mesh, "pipeline_cache_mesh_ps.png", "MeshPixel" },
		PipelineCase{ GeometryStages::TaskMesh, "pipeline_cache_task_mesh_ps.png", "TaskMeshPixel" }),
		[](const ::testing::TestParamInfo<PipelineCase>& info) { return std::string{ info.param.name }; });

	class GoldenPipelineDepthOnlyTest : public GoldenPipelineTest, public ::testing::WithParamInterface<PipelineCase>
	{
	};

	// PS 無し・カラー 0 枚の深度のみ PSO(compare ALWAYS、書き込みあり)。左 = 0.25、右 = 0.35、背景 = クリア深度 0.75。
	// 判定箱は float のまま完全一致で見る(golden の .hdr は RGBE で 0.35 → 0.3496 に量子化されているので相対許容で比べる)。
	TEST_P(GoldenPipelineDepthOnlyTest, Draw)
	{
		const PipelineCase& param{ GetParam() };
		const TestImageF image{ RenderDepthOnly(param.stages) };
		EXPECT_TRUE(DepthRegionIs(image, kLeftX, kLeftY, kBox, kDepthA)) << "PSO A の左三角形";
		EXPECT_TRUE(DepthRegionIs(image, kRightX, kRightY, kBox, kDepthB)) << "作り直した PSO B の右三角形";
		EXPECT_TRUE(DepthRegionIs(image, kBackgroundX, kBackgroundY, kBox, kFarDepth)) << "背景はクリア深度のまま";
		EXPECT_TRUE(MatchesGoldenHdr(image, param.golden));
	}

	INSTANTIATE_TEST_SUITE_P(Stages, GoldenPipelineDepthOnlyTest, ::testing::Values(
		PipelineCase{ GeometryStages::Vertex, "pipeline_cache_vs_only.hdr", "Vertex" },
		PipelineCase{ GeometryStages::Mesh, "pipeline_cache_mesh_only.hdr", "Mesh" },
		PipelineCase{ GeometryStages::TaskMesh, "pipeline_cache_task_mesh_only.hdr", "TaskMesh" }),
		[](const ::testing::TestParamInfo<PipelineCase>& info) { return std::string{ info.param.name }; });
}
// @thirdparty End - agfx
