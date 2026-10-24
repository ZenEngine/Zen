#pragma once
#include "SpdPass.h"
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <algorithm>
#include <bit>
#include <cstdint>

namespace zen
{
	class RenderGraph;
	class PsoCache;
	class ShaderLibrary;

	/** HzbPass::AddPass の結果(Hi-Z テクスチャと生成レベル数)。 */
	struct HzbResult final
	{
		RGTextureHandle texture{}; // 約半解像度(2 冪)の Hi-Z ピラミッド(R32_Float、各 texel = タイル内の最遠深度)
		uint16_t mipLevels{ 0 };   // 生成された mip 数
	};

	/**
	* 深度ピラミッド(Hi-Z)を SPD で 1 ディスパッチ生成する。reverse-Z なので Min 縮小
	* (各 texel = 被覆タイル内の最遠サーフェス深度)。GPU 駆動オクルージョンカリングの土台。
	*
	* mip0 = シーン深度の約半解像度(2 冪サイズ)。SPD がシーン深度(フル解像度)を source として読み、
	* Hi-Z の全 mip を書くのでコピーパスは不要。
	*
	* サイズは 2 冪に固定する(= 深度サイズを 2 冪へ切り上げた半分)。非 2 冪だと mip チェーンが
	* floor 縮小になり、SPD の 2 冪グリッド書き込みと「uv × (hzbSize >> mip)」のテクセルアドレッシングが
	* ずれて端の列/行が欠落し(Min 縮小では最遠値の欠落 = 過剰カリング)、mip 間の対応も歪む。
	* 2 冪なら全 mip が正確に 1/2 ずつ縮み、シフトによるサイズ計算とアドレッシングが厳密になる。
	*/
	class ZNRENDERER_API HzbPass final
	{
	public:
		HzbPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);

		HzbPass(const HzbPass&) = delete;
		HzbPass& operator=(const HzbPass&) = delete;

		[[nodiscard]] HzbResult AddPass(RenderGraph& graph, RGTextureHandle sceneDepth,
			uint32_t depthWidth, uint32_t depthHeight);

		/** Hi-Z のサイズ(= 深度サイズを 2 冪へ切り上げた半分。クラス冒頭コメント参照)。 */
		[[nodiscard]] static uint32_t HalfDimension(uint32_t depthDimension) noexcept
		{
			return (std::max)(1u, std::bit_ceil((std::max)(1u, depthDimension)) >> 1);
		}
		/** 深度サイズから Hi-Z の mip 数(SPD の 1 ディスパッチ上限 + テクスチャ mip 上限でクランプ)。 */
		[[nodiscard]] static uint16_t ComputeLevelCount(uint32_t depthWidth, uint32_t depthHeight) noexcept;

		/**
		* 既存テクスチャ(HistoryTexture の cur 等・永続)へ Hi-Z を書く。numLevels は outHzb の mip 数と
		* 一致させること(ComputeLevelCount で得た値)。オクルージョンカリングが次フレームに読む用。
		* reduction: メイン深度(reverse-Z)= Min(既定)/ シャドウマップ(標準 Z)= Max(最遠 = 最大値)。
		*/
		void AddPassInto(RenderGraph& graph, RGTextureHandle sceneDepth,
			uint32_t depthWidth, uint32_t depthHeight, RGTextureHandle outHzb, uint16_t numLevels,
			SpdReduction reduction = SpdReduction::Min);

	private:
		SpdPass _spd;
	};
}
