#include "GoldenTestCommon.h"
#include "../Shaders/Generated/GoldenShaders.h"
#include <ZnCore/Math/Color.h>
#include <ZnRhi/Rhi.h>
#include <cstdint>

// @thirdparty Begin - agfx
// 直接 DispatchMesh(mesh のみ / task + mesh)のテストは agfx の src/agfx/agfx_tests/tests/mesh_common.{h,cpp} /
// test_draw_mesh_shader.cpp / test_draw_task_mesh_shader.cpp と data/tests/golden を基に移植した。
// Copyright 2026 Amélie Heinrich
// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: Engine/Sources/RhiTests/Golden/LICENSE
// メッシュシェーダ(AS 含む)は機能フロアなので、デバイスが作れている時点で使える(スキップ分岐は無い)。
namespace zen::test
{
	namespace
	{
		constexpr uint32_t kSize{ 128 };

		// MeshDraw.slang の cbuffer MeshDrawPush と一致。
		struct MeshDrawPush
		{
			float tint[4]{ 1.0f, 1.0f, 1.0f, 1.0f };
			uint32_t groupCount{ 2 };
			uint32_t pad[3]{};
		};
		static_assert(sizeof(MeshDrawPush) == 32);
	}

	class GoldenMeshTest : public GoldenRhiTest
	{
	public:
		/** (0,0,0,1) でクリアし、メッシュ PSO で DispatchMesh(groupsX, 1, 1) した画像を返す。 */
		[[nodiscard]] TestImage RenderMesh(bool withTask, uint32_t groupsX)
		{
			const LinearColor clear{ 0.0f, 0.0f, 0.0f, 1.0f };
			const rhi::TextureHandle target{ CreateTarget(kSize, kSize, rhi::TextureFormat::R8G8B8A8_Unorm, clear, rhi::TextureUsage::None, u8"MeshDrawTarget") };

			rhi::MeshPipelineDesc desc{};
			if (withTask)
			{
				desc.amplificationShader = AsBytes(shaders::g_AsMeshDrawTwoTriangles);
				desc.meshShader = AsBytes(shaders::g_MsMeshDrawTwoTrianglesPayload);
			}
			else
			{
				desc.meshShader = AsBytes(shaders::g_MsMeshDrawTwoTriangles);
			}
			desc.pixelShader = AsBytes(shaders::g_PsMeshDrawTriangle);
			desc.raster.cullMode = rhi::CullMode::None;
			desc.numColorTargets = 1;
			desc.colorFormats[0] = rhi::TextureFormat::R8G8B8A8_Unorm;
			desc.debugName = u8"MeshDrawPSO";
			const rhi::PipelineHandle pso{ Device().CreateMeshPipeline(desc) };

			const MeshDrawPush push{};
			SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
				{
					ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::Rtv });
					rhi::RenderingInfo info{};
					info.numColorAttachments = 1;
					info.colorAttachments[0] = { .texture = target, .action = rhi::RenderTargetAction::Clear_Store, .clearColor = clear };
					ctx.BeginRendering(info);
					ctx.SetPipeline(pso);
					ctx.SetPushConstants(push);
					ctx.DispatchMesh(groupsX, 1, 1);
					ctx.EndRendering();
					ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Rtv, .after = rhi::PipelineAccess::CopySrc });
				});

			TestImage image{ ReadbackRgba8(target) };
			Device().DestroyPipeline(pso);
			Device().DestroyTexture(target);
			return image;
		}
	};

	// mesh のみ: DispatchMesh(2, 1, 1)。グループ g が三角形 g を、色セット g(頂点色の補間)で描く。
	TEST_F(GoldenMeshTest, DrawMeshShader)
	{
		const TestImage image{ RenderMesh(false, 2) };
		EXPECT_TRUE(MatchesGolden(image, "draw_mesh_shader.png"));
	}

	// task + mesh: task 1 グループが DispatchMesh(groupCount = 2) へ増幅し、色セットを payload で逆順に渡す
	// (mesh は位置を SV_GroupID、色を payload から得る)。payload が届かなければ mesh のみ版と同じ画像になり golden とずれる。
	// ホストが 2 グループ投げると三角形が 4 枚(重なり)になるので、ホストは 1 グループだけ投げる。
	TEST_F(GoldenMeshTest, DrawTaskMeshShader)
	{
		const TestImage image{ RenderMesh(true, 1) };
		EXPECT_TRUE(MatchesGolden(image, "draw_task_mesh_shader.png"));
	}
}
// @thirdparty End - agfx
