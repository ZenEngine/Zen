#include "VelocityPass.h"
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <cstring>

namespace zen
{
	VelocityPass::VelocityPass(rhi::Device& device, ShaderLibrary& shaders)
		: _device{ device }
	{
		// G-Buffer と同一の頂点変換(ジッタ入り viewProj)なので depth EQUAL が成立する。
		// カリング無し=マテリアル側 PSO の cull 設定に依らず同じ三角形群をラスタライズする。
		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = shaders.GetBytecode("Passes.MeshVelocity", "VsMeshVelocity");
		desc.pixelShader = shaders.GetBytecode("Passes.MeshVelocity", "PsMeshVelocity");
		desc.topology = rhi::PrimitiveTopology::TriangleList;
		desc.raster.cullMode = rhi::CullMode::None;
		desc.depthStencil.depthTestEnable = true;
		desc.depthStencil.depthWriteEnable = false;
		desc.depthStencil.depthCompareOp = rhi::CompareOp::Equal;
		desc.numColorTargets = 1;
		desc.colorFormats[0] = rhi::TextureFormat::R16G16_Float;
		desc.depthFormat = rhi::TextureFormat::D32_Float;
		desc.debugName = u8"MeshVelocityPipeline";
		_pipeline = device.CreateGraphicsPipeline(desc);
	}

	VelocityPass::~VelocityPass()
	{
		if (_pipeline.IsValid()) { _device.DestroyPipeline(_pipeline); }
	}

	RGTextureHandle VelocityPass::AddPass(RenderGraph& graph, RGTextureHandle sceneDepth,
		const MeshFeature* meshes, RenderView& view)
	{
		rhi::TextureDesc velocityDesc{};
		velocityDesc.width = view.Width();
		velocityDesc.height = view.Height();
		velocityDesc.format = rhi::TextureFormat::R16G16_Float;
		velocityDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle velocity{ graph.CreateTexture(u8"Velocity", velocityDesc) };

		// 動的メッシュの packet をローカル view へ収集(メインの draw list を汚さない)→ graph メモリへ。
		RenderView velocityView{};
		if (meshes != nullptr)
		{
			meshes->CollectVelocityPackets(velocityView);
		}
		const Span<const DrawPacket> collected{ velocityView.GetDrawPackets() };
		const Span<DrawPacket> packets{ graph.AllocateFrameArray<DrawPacket>(collected.size()) };
		if (!collected.empty())
		{
			std::memcpy(packets.data(), collected.data(), collected.size() * sizeof(DrawPacket));
		}

		struct VelocityPassData
		{
			RGTextureHandle velocity{};
			RGTextureHandle depth{};
			Span<const DrawPacket> packets{};
		};
		const VelocityPassData& pass{ graph.AddRasterPass<VelocityPassData>(
			u8"MeshVelocity",
			[&](RenderGraphBuilder& builder, VelocityPassData& passData)
			{
				passData.velocity = builder.UseColorTarget(graph.CreateRTV(velocity), rhi::RenderTargetAction::Clear_Store);
				// depth は EQUAL テストの**読み取り専用**アタッチ(read-only DSV + DsvRead 状態で整合)。
				passData.depth = builder.UseDepthTarget(graph.CreateDSV(sceneDepth), rhi::DepthStencilTargetAction::Load_Store, 0.0f,
					/*readOnly=*/true);
				passData.packets = Span<const DrawPacket>{ packets.data(), packets.size() };
			},
			[pipeline = _pipeline, viewConstantsVa = view.ViewConstants()](
				const RenderGraphRegistry& /*registry*/, const VelocityPassData& passData, rhi::CommandContext& commandContext)
			{
				if (passData.packets.empty())
				{
					return; // クリアだけで十分(全画素=カメラ再投影経路)
				}
				commandContext.SetPipeline(pipeline);                  // 全 packet 共通(set-once)
				commandContext.SetViewConstants(viewConstantsVa);      // b1: ジッタ入り viewProj + prevViewProj
				for (const DrawPacket& packet : passData.packets)
				{
					packet.Execute(commandContext);
				}
			}) };
		return pass.velocity;
	}
}
