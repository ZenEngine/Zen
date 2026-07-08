#pragma once
#include "SpdPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <cstdint>

namespace zen
{
	class RenderGraph;
	class ShaderLibrary;

	/** HzbPass::AddPass の結果(Hi-Z テクスチャと生成レベル数)。 */
	struct HzbResult final
	{
		RGTextureHandle texture{}; // 半解像度の Hi-Z ピラミッド(R32_Float、各 texel = タイル内の最遠深度)
		uint16_t mipLevels{ 0 };   // 生成された mip 数
	};

	/**
	* 深度ピラミッド(Hi-Z)を SPD で 1 ディスパッチ生成する。reverse-Z なので Min 縮小
	* (各 texel = 被覆タイル内の最遠サーフェス深度)。GPU 駆動オクルージョンカリングの土台。
	*
	* mip0 = シーン深度の半解像度。SPD がシーン深度(フル解像度)を source として読み、Hi-Z の
	* 全 mip を書くのでコピーパスは不要。
	*/
	class HzbPass final
	{
	public:
		HzbPass(rhi::Device& device, ShaderLibrary& shaders);

		HzbPass(const HzbPass&) = delete;
		HzbPass& operator=(const HzbPass&) = delete;

		[[nodiscard]] HzbResult AddPass(RenderGraph& graph, RGTextureHandle sceneDepth,
			uint32_t depthWidth, uint32_t depthHeight);

	private:
		SpdPass _spd;
	};
}
