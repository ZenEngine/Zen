#include "HzbPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include "SpdPass.h"
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/AssertionMacros.h>
#include <algorithm>
#include <bit>
#include <cstdint>

namespace zen
{
	namespace
	{
		// SPD が 1 パスで生成できる最大レベル数。
		constexpr uint16_t kHzbMaxLevels{ 12 };

		[[nodiscard]] uint16_t FloorLog2(uint32_t value) noexcept
		{
			return value == 0 ? uint16_t{ 0 } : static_cast<uint16_t>(std::bit_width(value) - 1);
		}
	}

	HzbPass::HzbPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _spd{ device, shaders, psoCache }
	{
	}

	uint16_t HzbPass::ComputeLevelCount(uint32_t depthWidth, uint32_t depthHeight) noexcept
	{
		const uint32_t hzbWidth{ (std::max)(1u, HalfDimension(depthWidth)) };
		const uint32_t hzbHeight{ (std::max)(1u, HalfDimension(depthHeight)) };
		// SPD の出力レベル数 = min(floor(log2(max(source 辺))), 12)。テクスチャの mip 上限にも収める。
		const uint16_t spdLevels{ (std::min)(FloorLog2((std::max)(depthWidth, depthHeight)), kHzbMaxLevels) };
		const uint16_t hzbMaxLevels{ static_cast<uint16_t>(FloorLog2((std::max)(hzbWidth, hzbHeight)) + 1) };
		return (std::max<uint16_t>)(1, (std::min)(spdLevels, hzbMaxLevels));
	}

	HzbResult HzbPass::AddPass(RenderGraph& graph, RGTextureHandle sceneDepth,
		uint32_t depthWidth, uint32_t depthHeight)
	{
		// Hi-Z mip0 = シーン深度の半解像度(SPD 出力レベル 0 = source の 2x2 縮小)。
		const uint32_t hzbWidth{ (std::max)(1u, HalfDimension(depthWidth)) };
		const uint32_t hzbHeight{ (std::max)(1u, HalfDimension(depthHeight)) };
		const uint16_t numLevels{ ComputeLevelCount(depthWidth, depthHeight) };

		rhi::TextureDesc hzbDesc{};
		hzbDesc.width = hzbWidth;
		hzbDesc.height = hzbHeight;
		hzbDesc.format = rhi::TextureFormat::R32_Float;
		hzbDesc.numMipLevels = static_cast<uint8_t>(numLevels);
		hzbDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle hzb{ graph.CreateTexture(u8"Hzb", hzbDesc) };

		AddPassInto(graph, sceneDepth, depthWidth, depthHeight, hzb, numLevels);

		return HzbResult{ .texture = hzb, .mipLevels = numLevels };
	}

	void HzbPass::AddPassInto(RenderGraph& graph, RGTextureHandle sceneDepth,
		uint32_t depthWidth, uint32_t depthHeight, RGTextureHandle outHzb, uint16_t numLevels,
		const SpdReduction reduction)
	{
		// SPD は source を Texture2DArray として読む。シーン深度(非配列)の Texture2DArray SRV(mip0)を渡す。
		const RGTextureSRV source{ graph.CreateSRV(sceneDepth, RGTextureSubresourceRange::Mip(0),
			rhi::TextureViewColorSpace::Default, rhi::TextureViewDimension::Texture2DArray) };

		// 既存(永続)テクスチャへ全 mip を書く。呼び出し側が outHzb を numLevels 付きで用意している前提。
		_spd.AddPass(graph, source, depthWidth, depthHeight, outHzb, /*baseOutputMip*/ 0, numLevels, reduction);
	}
}
