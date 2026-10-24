#include "RhiTestFixture.h"
#include "../Shaders/Generated/TestShaders.h"
#include <cstdint>
#include <ZnCore/Math/Color.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include "TestImage.h"
#include <cstring>

// メッシュシェーダ経路(メッシュ PSO + DispatchMesh / DispatchMeshIndirect)の疎通。
// メッシュシェーダは **機能フロア**(MeetsFeatureFloor が MeshShaderTier1 を要求する)なので、
// デバイスが作れている時点で必ず使える = スキップ分岐は無い。
namespace zen::test
{
	namespace
	{
		constexpr uint32_t kSize{ 128 };
		const LinearColor kBlack{ 0.0f, 0.0f, 0.0f, 1.0f };

		/** D3D12_DISPATCH_MESH_ARGUMENTS(グループ数 xyz)。 */
		struct DispatchMeshArgs { uint32_t x, y, z; };

		/** MS(三角形 1 枚)+ PS(per-primitive payload をそのまま色に出す)の PSO。 */
		[[nodiscard]] rhi::PipelineHandle CreateMeshPipeline(
			rhi::Device& device, Span<const std::byte> meshShader, Span<const std::byte> pixelShader, const char8_t* name)
		{
			rhi::MeshPipelineDesc desc{};
			desc.meshShader = meshShader;
			desc.pixelShader = pixelShader;
			desc.raster.cullMode = rhi::CullMode::None;
			desc.numColorTargets = 1;
			desc.colorFormats[0] = rhi::TextureFormat::R8G8B8A8_Unorm;
			desc.debugName = name;
			return device.CreateMeshPipeline(desc);
		}
	}

	// 直接 DispatchMesh: 1 グループ = 三角形 1 枚。中心が塗られ、角はクリア値のまま。
	TEST_F(RhiTest, DispatchMesh)
	{
		const rhi::TextureHandle target{ CreateColorTarget(kSize, kBlack, "DispatchMesh") };
		const rhi::PipelineHandle pso{ CreateMeshPipeline(
			Device(), AsBytes(shaders::g_MsTriangle), AsBytes(shaders::g_PsMeshPayload), u8"DispatchMeshPSO") };

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::Rtv });
				rhi::RenderingInfo info{};
				info.numColorAttachments = 1;
				info.colorAttachments[0] = { .texture = target, .action = rhi::RenderTargetAction::Clear_Store, .clearColor = kBlack };
				ctx.BeginRendering(info);
				ctx.SetPipeline(pso);
				ctx.DispatchMesh(1, 1, 1);
				ctx.EndRendering();
				ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Rtv, .after = rhi::PipelineAccess::CopySrc });
			});

		const TestImage image{ ReadbackRgba8(target) };
		// payload = groupId + 1 = 1 → R = 1/255 が中心に出る(= per-primitive 属性が PS へ届いている)。
		EXPECT_EQ(image.PixelAt(kSize / 2, kSize / 2)[0], 1u) << "中心の R = payload(groupId + 1)";
		EXPECT_EQ(image.PixelAt(2, 2)[0], 0u) << "角は三角形の外(クリア値)";
		SaveArtifact(image, "mesh_dispatch.png");

		Device().DestroyTexture(target);
		Device().DestroyPipeline(pso);
	}

	// DispatchMeshIndirect: グループ数を GPU 側のバッファから読む(VisBuffer ラスタと同じ形)。
	// グループ 2 個 = 同じ三角形を 2 回描くが、payload はグループごとに違う(後勝ちで 2 になる)。
	TEST_F(RhiTest, DispatchMeshIndirect)
	{
		const DispatchMeshArgs args{ 2, 1, 1 };
		const rhi::BufferHandle argsBuffer{ Device().CreateBuffer({ .sizeInBytes = sizeof(args),
			.usage = rhi::BufferUsage::Indirect | rhi::BufferUsage::CopyDst,
			.memory = rhi::MemoryAccess::GpuOnly, .debugName = u8"DispatchMeshArgs" }) };
		const rhi::BufferHandle staging{ Device().CreateBuffer({ .sizeInBytes = sizeof(args),
			.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"DispatchMeshStaging" }) };
		std::memcpy(Device().GetMappedAddress(staging), &args, sizeof(args));
		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.CopyBuffer(argsBuffer, 0, staging, 0, sizeof(args));
				ctx.Barrier(rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::IndirectArgs);
			});
		Device().DestroyBuffer(staging);

		const rhi::TextureHandle target{ CreateColorTarget(kSize, kBlack, "DispatchMeshIndirect") };
		const rhi::PipelineHandle pso{ CreateMeshPipeline(
			Device(), AsBytes(shaders::g_MsTriangle), AsBytes(shaders::g_PsMeshPayload), u8"DispatchMeshIndirectPSO") };

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::Rtv });
				rhi::RenderingInfo info{};
				info.numColorAttachments = 1;
				info.colorAttachments[0] = { .texture = target, .action = rhi::RenderTargetAction::Clear_Store, .clearColor = kBlack };
				ctx.BeginRendering(info);
				ctx.SetPipeline(pso);
				ctx.DispatchMeshIndirect(argsBuffer, 0);
				ctx.EndRendering();
				ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Rtv, .after = rhi::PipelineAccess::CopySrc });
			});

		const TestImage image{ ReadbackRgba8(target) };
		// グループ 0/1 が同じ三角形を描き、最後のグループの payload(= 2)が残る。
		// **1 グループしか起動していなければ 1 になる**ので、グループ数がバッファから読まれた証拠になる。
		EXPECT_EQ(image.PixelAt(kSize / 2, kSize / 2)[0], 2u) << "中心の R = 最後のグループの payload(groupId 1 + 1)";
		EXPECT_EQ(image.PixelAt(2, 2)[0], 0u) << "角は三角形の外(クリア値)";
		SaveArtifact(image, "mesh_dispatch_indirect.png");

		Device().DestroyBuffer(argsBuffer);
		Device().DestroyTexture(target);
		Device().DestroyPipeline(pso);
	}
}
