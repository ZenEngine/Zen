#include "GBufferPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>

#include <algorithm>

namespace zen
{
	GBufferOutput AddGBufferPass(
		RenderGraph& graph, uint32_t width, uint32_t height, Span<const DrawPacket> packets)
	{
		// G-Buffer 4 枚: baseColor / 法線(octahedral RG16F) / roughness・metallic・clearCoat・clearCoatRoughness(RGBA8) /
		// エミッシブ + マテリアル AO(RGBA16F。クリア = エミッシブ 0・AO 1)。
		const auto makeGBuffer = [&](const char8_t* name, rhi::TextureFormat format, const float* clearColor, const bool srgb = false) -> RGTextureHandle
		{
			rhi::TextureDesc desc{};
			desc.width = width;
			desc.height = height;
			desc.format = format;
			desc.srgb = srgb;
			desc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
			if (clearColor != nullptr)
			{
				std::copy(clearColor, clearColor + 4, desc.clearColor);
			}
			return graph.CreateTexture(name, desc);
		};
		const RGTextureHandle baseColor{ makeGBuffer(u8"GBufferBaseColor", kGBufferBaseColorFormat, nullptr, kGBufferBaseColorSrgb) };
		const RGTextureHandle normal{ makeGBuffer(u8"GBufferNormal", kGBufferNormalFormat, nullptr) };
		const RGTextureHandle rm{ makeGBuffer(u8"GBufferRoughnessMetallic", kGBufferRoughnessMetallicFormat, nullptr) };
		const RGTextureHandle emissive{ makeGBuffer(u8"GBufferEmissive", kGBufferEmissiveFormat, kGBufferEmissiveClearColor) };

		// 深度(reverse-Z: クリア値 0)。ライティングで SRV として読むので ShaderResource も付ける。
		rhi::TextureDesc depthDesc{};
		depthDesc.width = width;
		depthDesc.height = height;
		depthDesc.format = kGBufferDepthFormat;
		depthDesc.usage = rhi::TextureUsage::DepthStencil | rhi::TextureUsage::ShaderResource;
		depthDesc.clearDepth = 0.0f;
		const RGTextureHandle depth{ graph.CreateTexture(u8"ViewportDepth", depthDesc) };

		// ---- G-Buffer パス: MRT 4 枚 + 深度をクリアしてバインドし、メッシュ packet を Execute。 ----
		struct GBufferPassData
		{
			RGTextureHandle baseColor{};
			RGTextureHandle normal{};
			RGTextureHandle rm{};
			RGTextureHandle emissive{};
			RGTextureHandle depth{};
			Span<const DrawPacket> packets{};
		};
		const GBufferPassData& pass{ graph.AddRasterPass<GBufferPassData>(
			u8"GBuffer",
			[&](RasterPassBuilder& builder, GBufferPassData& passData)
			{
				passData.baseColor = builder.UseColorTarget(graph.CreateRTV(baseColor), rhi::RenderTargetAction::Clear_Store);
				passData.normal = builder.UseColorTarget(graph.CreateRTV(normal), rhi::RenderTargetAction::Clear_Store);
				passData.rm = builder.UseColorTarget(graph.CreateRTV(rm), rhi::RenderTargetAction::Clear_Store);
				passData.emissive = builder.UseColorTarget(graph.CreateRTV(emissive), rhi::RenderTargetAction::Clear_Store, GBufferEmissiveClearLinearColor());
				passData.depth = builder.UseDepthTarget(graph.CreateDSV(depth), rhi::DepthStencilTargetAction::Clear_Store, 0.0f);
				passData.packets = packets;
			},
			[](const RenderGraphRegistry& /*registry*/, const GBufferPassData& passData, rhi::CommandContext& commandContext)
			{
				for (const DrawPacket& packet : passData.packets)
				{
					packet.Execute(commandContext);
				}
			}) };

		return GBufferOutput{ pass.baseColor, pass.normal, pass.rm, pass.depth, pass.emissive };
	}

	void AddGBufferDrawPass(RenderGraph& graph, const GBufferOutput& targets, Span<const DrawPacket> packets,
		const bool clearTargets)
	{
		if (packets.empty())
		{
			return; // レガシー残なし(全インスタンスが VisBuffer 経路)
		}
		struct GBufferDrawPassData
		{
			Span<const DrawPacket> packets{};
		};
		graph.AddRasterPass<GBufferDrawPassData>(
			u8"GBufferLegacy",
			[&](RasterPassBuilder& builder, GBufferDrawPassData& passData)
			{
				// 既存ターゲットへの追記(Load)またはクリア: 非メッシュレットのレガシー描画を VisBuffer の深度に対する
				// 通常の depth test で合成する(リゾルブの前に描く場合はクリア = リゾルブが残りの画素を書く)。
				const rhi::RenderTargetAction action{ clearTargets
					? rhi::RenderTargetAction::Clear_Store : rhi::RenderTargetAction::Load_Store };
				builder.UseColorTarget(graph.CreateRTV(targets.baseColor), action);
				builder.UseColorTarget(graph.CreateRTV(targets.normal), action);
				builder.UseColorTarget(graph.CreateRTV(targets.rm), action);
				builder.UseColorTarget(graph.CreateRTV(targets.emissive), action, GBufferEmissiveClearLinearColor()); // G-Buffer PSO は 4 枚(MaterialShaderCache)
				builder.UseDepthTarget(graph.CreateDSV(targets.depth), rhi::DepthStencilTargetAction::Load_Store, 0.0f);
				passData.packets = packets;
			},
			[](const RenderGraphRegistry& /*registry*/, const GBufferDrawPassData& passData, rhi::CommandContext& commandContext)
			{
				for (const DrawPacket& packet : passData.packets)
				{
					packet.Execute(commandContext);
				}
			});
	}
}
