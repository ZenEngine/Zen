#include <ZnEngine/ViewportRenderer.h>
#include <ZnEngine/ViewportContext.h>
#include <ZnEngine/RenderScene.h>
#include <ZnEngine/CameraState.h>
#include <ZnEngine/RenderViewBuilder.h>
#include <ZnRenderCore/IRenderFeature.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/RhiTypes.h>

namespace zen
{
	RGTextureHandle RenderViewport(RenderGraph& graph, const ViewportContext& context)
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

		struct ClearPassData
		{
			RGTextureHandle color{};
			RGTextureHandle depth{};
		};
		const ClearPassData& cleared{ graph.AddRasterPass<ClearPassData>(
			u8"ViewportClear",
			[&](RenderGraphBuilder& builder, ClearPassData& passData)
			{
				passData.color = builder.UseColorTarget(viewportColor, rhi::RenderTargetAction::Clear_Store);
				passData.depth = builder.UseDepthTarget(viewportDepth, rhi::DepthStencilTargetAction::Clear_Store, 0.0f);
			},
			[](const RenderGraphRegistry& /*registry*/, const ClearPassData& /*passData*/, rhi::CommandContext& /*commandContext*/)
			{
			}) };

		// RenderView はサイズ確定後(ここ)に camera から生成する(初回/リサイズで不正にならない)。
		RenderView view{};
		if (const CameraState* camera{ context.Camera() })
		{
			view = BuildRenderView(*camera, width, height);
		}
		else
		{
			view.width = width;
			view.height = height;
		}

		RGTextureHandle color{ cleared.color };
		if (const RenderScene* scene{ context.Scene() })
		{
			for (IRenderFeature* feature : scene->Features())
			{
				color = feature->AddPasses(graph, view, color, cleared.depth);
			}
		}
		return color;
	}
}
