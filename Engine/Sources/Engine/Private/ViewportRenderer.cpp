#include <ZnEngine/ViewportRenderer.h>
#include <ZnEngine/ViewportContext.h>
#include <ZnEngine/RenderScene.h>
#include <ZnEngine/CameraState.h>
#include <ZnEngine/RenderViewBuilder.h>
#include <ZnRenderCore/IRenderFeature.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Containers/Span.h>
#include <cstring>

namespace zen
{
	RGTextureHandle RenderViewport(RenderGraph& graph, rhi::Device& device, const ViewportContext& context)
	{
		const uint32_t width{ context.GetViewport().Width() };
		const uint32_t height{ context.GetViewport().Height() };

		// オフスクリーン color(backbuffer と同形式)+ depth(reverse-Z: クリア値 0)。
		rhi::TextureDesc colorDesc{};
		colorDesc.width = width;
		colorDesc.height = height;
		colorDesc.format = rhi::TextureFormat::B8G8R8A8_Unorm;
		colorDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle viewportColor{ graph.CreateTexture(u8"ViewportColor", colorDesc) };

		rhi::TextureDesc depthDesc{};
		depthDesc.width = width;
		depthDesc.height = height;
		depthDesc.format = rhi::TextureFormat::D32_Float;
		depthDesc.usage = rhi::TextureUsage::DepthStencil;
		depthDesc.clearDepth = 0.0f;
		const RGTextureHandle viewportDepth{ graph.CreateTexture(u8"ViewportDepth", depthDesc) };

		// ローカル RenderView を組む(サイズ確定後=初回/リサイズで不正にならない)。
		RenderView view{};
		if (const CameraState* camera{ context.Camera() })
		{
			view = BuildRenderView(*camera, width, height);
		}
		else
		{
			view.SetDimensions(width, height);
		}

		// per-view 定数(viewProj)を upload し view へ GpuVA を載せる(ViewSrg)。feature は collect で読むだけ。
		const Matrix44f viewProj{ view.ViewProj() };
		const rhi::TransientAllocation viewConstants{ device.AllocateTransient(sizeof(Matrix44f), 256) };
		std::memcpy(viewConstants.cpuAddress, &viewProj, sizeof(Matrix44f));
		view.SetViewConstants(viewConstants.gpuAddress);

		// 各 feature が view へ DrawPacket を提出(O3DE RPI 流の collect。GPU upload は伴わない)。
		if (const RenderScene* scene{ context.Scene() })
		{
			for (IRenderFeature* feature : scene->Features())
			{
				feature->CollectDrawPackets(view);
			}
		}
		view.SortDrawPackets();

		// draw list を graph 所有のフレームメモリへコピー(外部寿命に依存しない=暗黙 lifetime を排除)。
		const Span<const DrawPacket> collected{ view.GetDrawPackets() };
		const Span<DrawPacket> packets{ graph.AllocateFrameArray<DrawPacket>(collected.size()) };
		if (!collected.empty())
		{
			std::memcpy(packets.data(), collected.data(), collected.size() * sizeof(DrawPacket));
		}

		// view 単位の forward パス 1 つ。color/depth をクリアしてバインドし、PassData の Span を Execute。
		struct ForwardPassData
		{
			RGTextureHandle color{};
			RGTextureHandle depth{};
			Span<const DrawPacket> packets{};
		};
		const ForwardPassData& forward{ graph.AddRasterPass<ForwardPassData>(
			u8"ViewportForward",
			[&](RenderGraphBuilder& builder, ForwardPassData& passData)
			{
				passData.color = builder.UseColorTarget(viewportColor, rhi::RenderTargetAction::Clear_Store);
				passData.depth = builder.UseDepthTarget(viewportDepth, rhi::DepthStencilTargetAction::Clear_Store, 0.0f);
				passData.packets = Span<const DrawPacket>{ packets.data(), packets.size() };
			},
			[](const RenderGraphRegistry& /*registry*/, const ForwardPassData& passData, rhi::CommandContext& commandContext)
			{
				for (const DrawPacket& packet : passData.packets)
				{
					packet.Execute(commandContext);
				}
			}) };

		return forward.color;
	}
}
