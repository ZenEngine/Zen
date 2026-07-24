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
		constexpr uint32_t kSize{ 256 };
		const LinearColor kBlack{ 0.0f, 0.0f, 0.0f, 1.0f };

		// ルート定数(Geometry.slangのcbuffer Pushと一致)。
		// HLSL cbufferのパッキング規則: float4は16バイト境界に置かれるためパディングが要る。
		struct GeomPush
		{
			uint32_t vbIndex{ 0 };   // offset 0
			uint32_t vbOffset{ 0 };  // offset 4
			uint32_t _pad0[2]{};     // offset 8 (float4を16バイト境界へ)
			float pushColor[4]{};    // offset 16
			uint32_t discardWidth{ 0 }; // offset 32
		};

		struct Vertex { float pos[2]; float color[4]; };
		static_assert(sizeof(Vertex) == 24);
	}

	// SV_VertexID生成の三角形 + 頂点カラー補間。
	TEST_F(RhiTest, DrawTriangle)
	{
		const rhi::TextureHandle target{ CreateColorTarget(kSize, kBlack, "Triangle") };
		const rhi::PipelineHandle pso{ CreateColorPipeline(AsBytes(shaders::g_VsColor), AsBytes(shaders::g_PsColor), "TrianglePSO") };

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::Rtv });
				rhi::RenderingInfo info{};
				info.numColorAttachments = 1;
				info.colorAttachments[0] = { .texture = target, .action = rhi::RenderTargetAction::Clear_Store, .clearColor = kBlack };
				ctx.BeginRendering(info);
				ctx.SetPipeline(pso);
				ctx.Draw(3);
				ctx.EndRendering();
				ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Rtv, .after = rhi::PipelineAccess::CopySrc });
			});

		const TestImage image{ ReadbackRgba8(target) };
		const uint8_t* center{ image.PixelAt(kSize / 2, kSize / 2) };
		EXPECT_GT(center[0] + center[1] + center[2], 0);
		EXPECT_EQ(image.PixelAt(2, 2)[0], 0u);
		SaveArtifact(image, "draw_triangle.png");

		Device().DestroyTexture(target);
		Device().DestroyPipeline(pso);
	}

	// 頂点プリング(bindless ByteAddressBuffer)。
	TEST_F(RhiTest, DrawVertexPulling)
	{
		const Vertex verts[3]{
			{ {  0.0f,  0.6f }, { 1, 0, 0, 1 } },
			{ { -0.6f, -0.6f }, { 1, 0, 0, 1 } },
			{ {  0.6f, -0.6f }, { 1, 0, 0, 1 } } };
		const rhi::BufferHandle vb{ Device().CreateBuffer({ .sizeInBytes = sizeof(verts),
			.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Upload, .debugName = u8"VB" }) };
		std::memcpy(Device().GetMappedAddress(vb), verts, sizeof(verts));

		const rhi::TextureHandle target{ CreateColorTarget(kSize, kBlack, "VertexPull") };
		const rhi::PipelineHandle pso{ CreateColorPipeline(AsBytes(shaders::g_VsPull), AsBytes(shaders::g_PsColor), "VertexPullPSO") };
		GeomPush push{}; push.vbIndex = Device().GetSrvIndex(vb);

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::Rtv });
				rhi::RenderingInfo info{};
				info.numColorAttachments = 1;
				info.colorAttachments[0] = { .texture = target, .action = rhi::RenderTargetAction::Clear_Store, .clearColor = kBlack };
				ctx.BeginRendering(info);
				ctx.SetPipeline(pso);
				ctx.SetPushConstants(push);
				ctx.Draw(3);
				ctx.EndRendering();
				ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Rtv, .after = rhi::PipelineAccess::CopySrc });
			});

		const TestImage image{ ReadbackRgba8(target) };
		const uint8_t* center{ image.PixelAt(kSize / 2, kSize / 2) };
		EXPECT_NEAR(center[0], 255, 1);
		EXPECT_EQ(center[1], 0u);
		SaveArtifact(image, "draw_vertex_pull.png");

		Device().DestroyBuffer(vb);
		Device().DestroyTexture(target);
		Device().DestroyPipeline(pso);
	}

	// インデックス描画(インデックスバッファでクアッドを2三角形で描く)。
	TEST_F(RhiTest, DrawIndexed)
	{
		const Vertex verts[4]{
			{ { -0.7f,  0.7f }, { 0, 1, 0, 1 } },
			{ {  0.7f,  0.7f }, { 0, 1, 0, 1 } },
			{ { -0.7f, -0.7f }, { 0, 1, 0, 1 } },
			{ {  0.7f, -0.7f }, { 0, 1, 0, 1 } } };
		const uint16_t indices[6]{ 0, 1, 2, 2, 1, 3 };

		const rhi::BufferHandle vb{ Device().CreateBuffer({ .sizeInBytes = sizeof(verts),
			.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Upload, .debugName = u8"IdxVB" }) };
		std::memcpy(Device().GetMappedAddress(vb), verts, sizeof(verts));
		const rhi::BufferHandle ib{ Device().CreateBuffer({ .sizeInBytes = sizeof(indices),
			.usage = rhi::BufferUsage::Index | rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Upload, .debugName = u8"IB" }) };
		std::memcpy(Device().GetMappedAddress(ib), indices, sizeof(indices));

		const rhi::TextureHandle target{ CreateColorTarget(kSize, kBlack, "Indexed") };
		const rhi::PipelineHandle pso{ CreateColorPipeline(AsBytes(shaders::g_VsPull), AsBytes(shaders::g_PsColor), "IndexedPSO") };
		GeomPush push{}; push.vbIndex = Device().GetSrvIndex(vb);

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::Rtv });
				rhi::RenderingInfo info{};
				info.numColorAttachments = 1;
				info.colorAttachments[0] = { .texture = target, .action = rhi::RenderTargetAction::Clear_Store, .clearColor = kBlack };
				ctx.BeginRendering(info);
				ctx.SetPipeline(pso);
				ctx.SetPushConstants(push);
				ctx.SetIndexBuffer(Device().GetGpuAddress(ib), sizeof(indices), rhi::IndexFormat::Uint16);
				ctx.DrawIndexed(6);
				ctx.EndRendering();
				ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Rtv, .after = rhi::PipelineAccess::CopySrc });
			});

		const TestImage image{ ReadbackRgba8(target) };
		// クアッドはNDC -0.7..0.7(画面の約15%〜85%)を覆う。中央と内側の点が緑。
		EXPECT_NEAR(image.PixelAt(kSize / 2, kSize / 2)[1], 255, 1);
		EXPECT_NEAR(image.PixelAt(kSize / 3, kSize / 3)[1], 255, 1);
		SaveArtifact(image, "draw_indexed.png");

		Device().DestroyBuffer(vb);
		Device().DestroyBuffer(ib);
		Device().DestroyTexture(target);
		Device().DestroyPipeline(pso);
	}

	// インスタンシング(Draw instanceCount=2、左赤・右緑)。
	TEST_F(RhiTest, DrawInstanced)
	{
		const rhi::TextureHandle target{ CreateColorTarget(kSize, kBlack, "Instanced") };
		const rhi::PipelineHandle pso{ CreateColorPipeline(AsBytes(shaders::g_VsInstanced), AsBytes(shaders::g_PsColor), "InstancedPSO") };

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::Rtv });
				rhi::RenderingInfo info{};
				info.numColorAttachments = 1;
				info.colorAttachments[0] = { .texture = target, .action = rhi::RenderTargetAction::Clear_Store, .clearColor = kBlack };
				ctx.BeginRendering(info);
				ctx.SetPipeline(pso);
				ctx.Draw(3, 2);
				ctx.EndRendering();
				ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Rtv, .after = rhi::PipelineAccess::CopySrc });
			});

		const TestImage image{ ReadbackRgba8(target) };
		// 左の三角形=赤、右=緑。各三角形の重心付近を見る。
		const uint8_t* left{ image.PixelAt(kSize / 4, kSize / 2) };
		const uint8_t* right{ image.PixelAt(kSize * 3 / 4, kSize / 2) };
		EXPECT_GT(left[0], 200u);  // 赤
		EXPECT_GT(right[1], 200u); // 緑
		SaveArtifact(image, "draw_instanced.png");

		Device().DestroyTexture(target);
		Device().DestroyPipeline(pso);
	}

	// push constantsの色がPSへ届くこと。
	TEST_F(RhiTest, DrawPushConstants)
	{
		const rhi::TextureHandle target{ CreateColorTarget(kSize, kBlack, "Push") };
		const rhi::PipelineHandle pso{ CreateColorPipeline(AsBytes(shaders::g_VsFullscreenGeom), AsBytes(shaders::g_PsPushColor), "PushPSO") };
		GeomPush push{}; push.pushColor[0] = 0.2f; push.pushColor[1] = 0.4f; push.pushColor[2] = 0.8f; push.pushColor[3] = 1.0f;

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::Rtv });
				rhi::RenderingInfo info{};
				info.numColorAttachments = 1;
				info.colorAttachments[0] = { .texture = target, .action = rhi::RenderTargetAction::Clear_Store, .clearColor = kBlack };
				ctx.BeginRendering(info);
				ctx.SetPipeline(pso);
				ctx.SetPushConstants(push);
				ctx.Draw(3);
				ctx.EndRendering();
				ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Rtv, .after = rhi::PipelineAccess::CopySrc });
			});

		const TestImage image{ ReadbackRgba8(target) };
		const uint8_t* p{ image.PixelAt(kSize / 2, kSize / 2) };
		EXPECT_NEAR(p[0], 51, 2);   // 0.2*255
		EXPECT_NEAR(p[1], 102, 2);  // 0.4*255
		EXPECT_NEAR(p[2], 204, 2);  // 0.8*255
		SaveArtifact(image, "draw_push_constants.png");

		Device().DestroyTexture(target);
		Device().DestroyPipeline(pso);
	}

	// アルファブレンド(青クリアに半透明赤を重ねて紫になる)。
	TEST_F(RhiTest, AlphaBlend)
	{
		const LinearColor blue{ 0.0f, 0.0f, 1.0f, 1.0f };
		const rhi::TextureHandle target{ CreateColorTarget(kSize, blue, "AlphaBlend") };

		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = AsBytes(shaders::g_VsFullscreenGeom);
		desc.pixelShader = AsBytes(shaders::g_PsAlpha);
		desc.topology = rhi::PrimitiveTopology::TriangleList;
		desc.raster.cullMode = rhi::CullMode::None;
		desc.numColorTargets = 1;
		desc.colorFormats[0] = rhi::TextureFormat::R8G8B8A8_Unorm;
		desc.blend[0] = { .blendEnable = true,
			.srcColor = rhi::BlendFactor::SrcAlpha, .dstColor = rhi::BlendFactor::InvSrcAlpha, .colorOp = rhi::BlendOp::Add,
			.srcAlpha = rhi::BlendFactor::One, .dstAlpha = rhi::BlendFactor::InvSrcAlpha, .alphaOp = rhi::BlendOp::Add, .writeMask = 0xF };
		desc.debugName = u8"AlphaBlendPSO";
		const rhi::PipelineHandle pso{ Device().CreateGraphicsPipeline(desc) };

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::Rtv });
				rhi::RenderingInfo info{};
				info.numColorAttachments = 1;
				info.colorAttachments[0] = { .texture = target, .action = rhi::RenderTargetAction::Clear_Store, .clearColor = blue };
				ctx.BeginRendering(info);
				ctx.SetPipeline(pso);
				ctx.Draw(3);
				ctx.EndRendering();
				ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Rtv, .after = rhi::PipelineAccess::CopySrc });
			});

		const TestImage image{ ReadbackRgba8(target) };
		// 結果 = src.rgb*0.5 + dst.rgb*0.5 = 赤0.5 + 青0.5 → R~128, B~128。
		const uint8_t* p{ image.PixelAt(kSize / 2, kSize / 2) };
		EXPECT_NEAR(p[0], 128, 4);
		EXPECT_LT(p[1], 8u);
		EXPECT_NEAR(p[2], 128, 4);
		SaveArtifact(image, "alpha_blend.png");

		Device().DestroyTexture(target);
		Device().DestroyPipeline(pso);
	}

	// fragment discard(左半分を捨て、右半分のみ白)。
	TEST_F(RhiTest, FragmentDiscard)
	{
		const rhi::TextureHandle target{ CreateColorTarget(kSize, kBlack, "Discard") };
		const rhi::PipelineHandle pso{ CreateColorPipeline(AsBytes(shaders::g_VsFullscreenGeom), AsBytes(shaders::g_PsDiscard), "DiscardPSO") };
		GeomPush push{}; push.discardWidth = kSize;

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::Rtv });
				rhi::RenderingInfo info{};
				info.numColorAttachments = 1;
				info.colorAttachments[0] = { .texture = target, .action = rhi::RenderTargetAction::Clear_Store, .clearColor = kBlack };
				ctx.BeginRendering(info);
				ctx.SetPipeline(pso);
				ctx.SetPushConstants(push);
				ctx.Draw(3);
				ctx.EndRendering();
				ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Rtv, .after = rhi::PipelineAccess::CopySrc });
			});

		const TestImage image{ ReadbackRgba8(target) };
		EXPECT_EQ(image.PixelAt(kSize / 4, kSize / 2)[0], 0u);       // 左=破棄(黒)
		EXPECT_NEAR(image.PixelAt(kSize * 3 / 4, kSize / 2)[0], 255, 1); // 右=白
		SaveArtifact(image, "fragment_discard.png");

		Device().DestroyTexture(target);
		Device().DestroyPipeline(pso);
	}
}
