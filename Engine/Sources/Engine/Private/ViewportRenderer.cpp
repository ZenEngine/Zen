#include <ZnEngine/ViewportRenderer.h>
#include <ZnEngine/ViewportContext.h>
#include <ZnEngine/RenderScene.h>
#include <ZnEngine/CameraState.h>
#include <ZnEngine/RenderViewBuilder.h>
#include <ZnRenderCore/IRenderFeature.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderer/DeferredRenderer.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Containers/Span.h>
#include <cstdint>
#include <cstring>

namespace zen
{
	namespace
	{
		// PerView.slang の PerView と一致(144B)。viewProj + invViewProj + cameraWorldPos。
		struct PerViewConstants final
		{
			Matrix44f viewProj;
			Matrix44f invViewProj;
			float cameraWorldPos[3];
			float _pad0;
		};
		static_assert(sizeof(PerViewConstants) == 144, "PerView 定数のサイズがシェーダと一致しない");
	}

	// Deferred: G-Buffer(MeshFeature が MRT へ書く)→ フルスクリーンのライティングパスで合成する。
	RGTextureHandle RenderViewport(RenderGraph& graph, rhi::Device& device, const ViewportContext& context)
	{
		const uint32_t width{ context.GetViewport().Width() };
		const uint32_t height{ context.GetViewport().Height() };

		// 最終 lit color(backbuffer と同形式)。ライティングパスの出力 = 返り値。
		rhi::TextureDesc colorDesc{};
		colorDesc.width = width;
		colorDesc.height = height;
		colorDesc.format = rhi::TextureFormat::B8G8R8A8_Unorm;
		colorDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle viewportColor{ graph.CreateTexture(u8"ViewportColor", colorDesc) };

		// G-Buffer 3 枚: baseColor / 法線(octahedral RG16F) / roughness・metallic(RG8)。
		auto makeGBuffer = [&](const char8_t* name, rhi::TextureFormat format) -> RGTextureHandle
		{
			rhi::TextureDesc desc{};
			desc.width = width;
			desc.height = height;
			desc.format = format;
			desc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
			return graph.CreateTexture(name, desc);
		};
		const RGTextureHandle gBaseColor{ makeGBuffer(u8"GBufferBaseColor", rhi::TextureFormat::B8G8R8A8_Unorm) };
		const RGTextureHandle gNormal{ makeGBuffer(u8"GBufferNormal", rhi::TextureFormat::R16G16_Float) };
		const RGTextureHandle gRm{ makeGBuffer(u8"GBufferRoughnessMetallic", rhi::TextureFormat::R8G8_Unorm) };

		// 深度(reverse-Z: クリア値 0)。ライティングで SRV として読むので ShaderResource も付ける。
		rhi::TextureDesc depthDesc{};
		depthDesc.width = width;
		depthDesc.height = height;
		depthDesc.format = rhi::TextureFormat::D32_Float;
		depthDesc.usage = rhi::TextureUsage::DepthStencil | rhi::TextureUsage::ShaderResource;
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

		// per-view 定数(viewProj + invViewProj + cameraWorldPos)を upload し view へ GpuVA を載せる。
		PerViewConstants perView{};
		perView.viewProj = view.ViewProj();
		perView.invViewProj = view.ViewProj().InverseFast();
		if (const CameraState* camera{ context.Camera() })
		{
			std::memcpy(perView.cameraWorldPos, &camera->position, sizeof(perView.cameraWorldPos));
		}
		const rhi::TransientAllocation viewConstants{ device.AllocateTransient(sizeof(PerViewConstants), 256) };
		std::memcpy(viewConstants.cpuAddress, &perView, sizeof(PerViewConstants));
		view.SetViewConstants(viewConstants.gpuAddress);
		const rhi::GpuVA viewConstantsVa{ viewConstants.gpuAddress };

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

		// ---- G-Buffer パス: MRT 3 枚 + 深度をクリアしてバインドし、メッシュ packet を Execute。 ----
		struct GBufferPassData
		{
			RGTextureHandle baseColor{};
			RGTextureHandle normal{};
			RGTextureHandle rm{};
			RGTextureHandle depth{};
			Span<const DrawPacket> packets{};
		};
		const GBufferPassData& gbuffer{ graph.AddRasterPass<GBufferPassData>(
			u8"GBuffer",
			[&](RenderGraphBuilder& builder, GBufferPassData& passData)
			{
				passData.baseColor = builder.UseColorTarget(gBaseColor, rhi::RenderTargetAction::Clear_Store);
				passData.normal = builder.UseColorTarget(gNormal, rhi::RenderTargetAction::Clear_Store);
				passData.rm = builder.UseColorTarget(gRm, rhi::RenderTargetAction::Clear_Store);
				passData.depth = builder.UseDepthTarget(viewportDepth, rhi::DepthStencilTargetAction::Clear_Store, 0.0f);
				passData.packets = Span<const DrawPacket>{ packets.data(), packets.size() };
			},
			[](const RenderGraphRegistry& /*registry*/, const GBufferPassData& passData, rhi::CommandContext& commandContext)
			{
				for (const DrawPacket& packet : passData.packets)
				{
					packet.Execute(commandContext);
				}
			}) };

		// Deferred 資源が無ければライティングできない。退避として baseColor(未ライティング)を返す。
		DeferredRenderer* deferred{ context.GetDeferredRenderer() };
		if (deferred == nullptr)
		{
			return gbuffer.baseColor;
		}

		// ---- ライティングパス: G-Buffer + 深度を読み、ライトを累積して viewportColor へ書く。 ----
		struct LightingPassData
		{
			RGTextureHandle baseColor{};
			RGTextureHandle normal{};
			RGTextureHandle rm{};
			RGTextureHandle depth{};
			RGTextureHandle output{};
		};
		const LightingPassData& lighting{ graph.AddRasterPass<LightingPassData>(
			u8"DeferredLighting",
			[&](RenderGraphBuilder& builder, LightingPassData& passData)
			{
				passData.baseColor = builder.Read(gbuffer.baseColor, rhi::PipelineAccess::SrvPixel);
				passData.normal = builder.Read(gbuffer.normal, rhi::PipelineAccess::SrvPixel);
				passData.rm = builder.Read(gbuffer.rm, rhi::PipelineAccess::SrvPixel);
				passData.depth = builder.Read(gbuffer.depth, rhi::PipelineAccess::SrvPixel);
				passData.output = builder.UseColorTarget(viewportColor, rhi::RenderTargetAction::Clear_Store);
			},
			[&device, deferred, viewConstantsVa](const RenderGraphRegistry& registry, const LightingPassData& passData, rhi::CommandContext& commandContext)
			{
				struct DeferredLightingPush final
				{
					uint32_t baseColorIndex;
					uint32_t normalIndex;
					uint32_t rmIndex;
					uint32_t depthIndex;
					uint32_t lightBufferIndex;
					uint32_t lightCount;
				};
				const DeferredLightingPush push{
					device.GetSrvIndex(registry.GetTexture(passData.baseColor)),
					device.GetSrvIndex(registry.GetTexture(passData.normal)),
					device.GetSrvIndex(registry.GetTexture(passData.rm)),
					device.GetSrvIndex(registry.GetTexture(passData.depth)),
					deferred->LightBufferSrv(),
					deferred->LightCount(),
				};
				commandContext.SetPipeline(deferred->LightingPipeline());
				commandContext.SetFrameConstants(viewConstantsVa); // b1: PerView(invViewProj/cameraWorldPos)
				commandContext.SetPushConstants(push);
				commandContext.Draw(3, 1, 0, 0); // フルスクリーン三角形
			}) };

		return lighting.output;
	}
}
