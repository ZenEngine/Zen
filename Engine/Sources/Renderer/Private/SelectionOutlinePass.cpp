#include "SelectionOutlinePass.h"
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
// 合成パスのパス定数(b2)の生成ミラー(レイアウトは static_assert 済み)。
#include <Passes/SelectionOutline.PsSelectionOutline.g.h>
#include <cstring>

namespace zen
{
	namespace shadergen = generated::targets::windows_dx12;

	namespace
	{
		// 縁取りの見た目(オレンジ・2px)。必要になったら設定/CVar 化する。
		constexpr float kOutlineColor[4]{ 1.0f, 0.55f, 0.1f, 1.0f };
		constexpr uint32_t kOutlineThicknessPx{ 2 };
	}

	SelectionOutlinePass::SelectionOutlinePass(rhi::Device& device, ShaderLibrary& shaders)
		: _device{ device }
	{
		// マスク PSO(選択シルエット)。深度なし=遮蔽越しでも全シルエットを出す。
		{
			rhi::GraphicsPipelineDesc desc{};
			desc.vertexShader = shaders.GetBytecode("Passes.SelectionOutline", "VsSelectionMask");
			desc.pixelShader = shaders.GetBytecode("Passes.SelectionOutline", "PsSelectionMask");
			desc.topology = rhi::PrimitiveTopology::TriangleList;
			desc.raster.cullMode = rhi::CullMode::None;
			desc.depthStencil.depthTestEnable = false;
			desc.depthStencil.depthWriteEnable = false;
			desc.numColorTargets = 1;
			desc.colorFormats[0] = rhi::TextureFormat::R8_Unorm;
			desc.depthFormat = rhi::TextureFormat::Undefined;
			desc.debugName = u8"SelectionMaskPipeline";
			_maskPipeline = device.CreateGraphicsPipeline(desc);
		}

		// 合成 PSO(エッジ検出 → LDR へプリマルチプライド アルファでブレンド。GridPass と同じ規約)。
		{
			rhi::GraphicsPipelineDesc desc{};
			desc.vertexShader = shaders.GetBytecode("Passes.SelectionOutline", "VsSelectionOutline");
			desc.pixelShader = shaders.GetBytecode("Passes.SelectionOutline", "PsSelectionOutline");
			desc.topology = rhi::PrimitiveTopology::TriangleList;
			desc.raster.cullMode = rhi::CullMode::None;
			desc.depthStencil.depthTestEnable = false;
			desc.depthStencil.depthWriteEnable = false;
			desc.numColorTargets = 1;
			desc.colorFormats[0] = rhi::TextureFormat::B8G8R8A8_Unorm;
			desc.blend[0].blendEnable = true;
			desc.blend[0].srcColor = rhi::BlendFactor::One;
			desc.blend[0].dstColor = rhi::BlendFactor::InvSrcAlpha;
			desc.blend[0].colorOp = rhi::BlendOp::Add;
			desc.blend[0].srcAlpha = rhi::BlendFactor::One;
			desc.blend[0].dstAlpha = rhi::BlendFactor::InvSrcAlpha;
			desc.blend[0].alphaOp = rhi::BlendOp::Add;
			desc.depthFormat = rhi::TextureFormat::Undefined;
			desc.debugName = u8"SelectionOutlinePipeline";
			_compositePipeline = device.CreateGraphicsPipeline(desc);
		}
	}

	SelectionOutlinePass::~SelectionOutlinePass()
	{
		if (_compositePipeline.IsValid()) { _device.DestroyPipeline(_compositePipeline); }
		if (_maskPipeline.IsValid()) { _device.DestroyPipeline(_maskPipeline); }
	}

	RGTextureHandle SelectionOutlinePass::AddPass(RenderGraph& graph, RGTextureHandle ldrColor,
		const MeshFeature* meshes, RenderView& view)
	{
		if (meshes == nullptr || !meshes->HasSelection())
		{
			return ldrColor; // 選択なし = 何もしない(パスも積まない)
		}

		const uint32_t width{ view.Width() };
		const uint32_t height{ view.Height() };

		// 選択マスク(R8_Unorm、クリア 0)。
		rhi::TextureDesc maskDesc{};
		maskDesc.width = width;
		maskDesc.height = height;
		maskDesc.format = rhi::TextureFormat::R8_Unorm;
		maskDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle maskTexture{ graph.CreateTexture(u8"SelectionMask", maskDesc) };

		// 選択インスタンスの packet をローカル view へ収集 → graph メモリへ。
		RenderView maskView{};
		meshes->CollectSelectionMaskPackets(maskView);
		const Span<const DrawPacket> collected{ maskView.GetDrawPackets() };
		const Span<DrawPacket> packets{ graph.AllocateFrameArray<DrawPacket>(collected.size()) };
		if (!collected.empty())
		{
			std::memcpy(packets.data(), collected.data(), collected.size() * sizeof(DrawPacket));
		}

		// ---- パス 1: マスク描画。 ----
		struct MaskPassData
		{
			RGTextureHandle mask{};
			Span<const DrawPacket> packets{};
		};
		const MaskPassData& maskPass{ graph.AddRasterPass<MaskPassData>(
			u8"SelectionMask",
			[&](RenderGraphBuilder& builder, MaskPassData& passData)
			{
				passData.mask = builder.UseColorTarget(maskTexture, rhi::RenderTargetAction::Clear_Store);
				passData.packets = Span<const DrawPacket>{ packets.data(), packets.size() };
			},
			[pipeline = _maskPipeline, viewConstantsVa = view.ViewConstants()](
				const RenderGraphRegistry& /*registry*/, const MaskPassData& passData, rhi::CommandContext& commandContext)
			{
				commandContext.SetPipeline(pipeline);             // 全 packet 共通(set-once)
				commandContext.SetViewConstants(viewConstantsVa); // b1: メインビューの viewProj
				for (const DrawPacket& packet : passData.packets)
				{
					packet.Execute(commandContext);
				}
			}) };

		// ---- パス 2: エッジ検出 → LDR へ合成。 ----
		struct CompositePassData
		{
			RGTextureHandle mask{};
			RGTextureHandle output{};
		};
		const CompositePassData& composite{ graph.AddRasterPass<CompositePassData>(
			u8"SelectionOutline",
			[&](RenderGraphBuilder& builder, CompositePassData& passData)
			{
				passData.mask = builder.Read(maskPass.mask, rhi::PipelineAccess::SrvPixel);
				passData.output = builder.UseColorTarget(ldrColor, rhi::RenderTargetAction::Load_Store);
			},
			[device = &_device, pipeline = _compositePipeline, width, height](
				const RenderGraphRegistry& registry, const CompositePassData& passData, rhi::CommandContext& commandContext)
			{
				shadergen::gOutlineConstantsCB constants{};
				constants.maskIndex = device->GetSrvIndex(registry.GetTexture(passData.mask));
				constants.thicknessPx = kOutlineThicknessPx;
				constants.screenWidth = width;
				constants.screenHeight = height;
				std::memcpy(&constants.color, kOutlineColor, sizeof(kOutlineColor));
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Draw(3, 1, 0, 0); // フルスクリーン三角形
			}) };

		return composite.output;
	}
}
