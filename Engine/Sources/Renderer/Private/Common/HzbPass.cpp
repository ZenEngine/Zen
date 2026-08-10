#include "HzbPass.h"
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <algorithm>
#include <bit>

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
		// Hi-Z は 2 冪サイズ(HalfDimension)なのでフルチェーン = log2(最大辺) + 1。
		// SPD の 1 ディスパッチ上限(12)にも収める。
		const uint32_t hzbMax{ (std::max)(HalfDimension(depthWidth), HalfDimension(depthHeight)) };
		const uint16_t fullChain{ static_cast<uint16_t>(FloorLog2(hzbMax) + 1) };
		return (std::max<uint16_t>)(1, (std::min)(fullChain, kHzbMaxLevels));
	}

	HzbResult HzbPass::AddPass(RenderGraph& graph, RGTextureHandle sceneDepth,
		uint32_t depthWidth, uint32_t depthHeight)
	{
		// Hi-Z mip0 = シーン深度の約半解像度(2 冪。HalfDimension 参照)。
		const uint32_t hzbWidth{ HalfDimension(depthWidth) };
		const uint32_t hzbHeight{ HalfDimension(depthHeight) };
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

		// 既存(永続)テクスチャへ全 mip を書く。呼び出し側が outHzb を HalfDimension サイズ +
		// numLevels 付きで用意している前提。出力サイズ(2 冪)を渡し、SPD がソースを端クランプで写像する。
		_spd.AddPass(graph, source, depthWidth, depthHeight,
			HalfDimension(depthWidth), HalfDimension(depthHeight), outHzb, /*baseOutputMip*/ 0, numLevels, reduction);
	}
}
