#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>

namespace zen
{
	class RenderGraph;
	class PsoCache;
	class ShaderLibrary;

	/** 縮小演算。Average=カラーミップ、Min/Max=Hi-Z(reverse-Z は Min、標準 Z は Max)。 */
	enum class SpdReduction : uint8_t
	{
		Average,
		Min,
		Max,
	};

	/**
	* 単一パスのミップチェーン生成(SPD)。1 ディスパッチで最大 12 レベルの縮小を行う再利用パス。
	*
	* source(フル解像度 SRV)から output チェーンの baseOutputMip 以降を生成する:
	*   output レベル k(= source を 2^(k+1) 縮小)を chain の mip (baseOutputMip + k) へ書く。
	* - Hi-Z: source = シーン深度、chain = 半解像度 Hi-Z、baseOutputMip = 0(チェーン全 mip を生成)。
	* - インプレースのカラーミップ: source = chain mip0 の SRV、baseOutputMip = 1。
	*
	* SPD はワークグループ間同期にアトミックカウンタ + mip6 受け渡しスクラッチを使う(bindless では
	* coherent 修飾が使えないため)。両バッファは本パスが所有し、アトミックは初回のみゼロ初期化する。
	* 現状スライス数は 1(2D テクスチャ)のみ対応。
	*/
	class ZNRENDERER_API SpdPass final
	{
	public:
		SpdPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~SpdPass();

		SpdPass(const SpdPass&) = delete;
		SpdPass& operator=(const SpdPass&) = delete;

		/**
		* source から chain の [baseOutputMip, baseOutputMip + numLevels) を 1 ディスパッチで生成する。
		* source は SPD が Texture2DArray として読むため、呼び出し側は Texture2DArray 次元の SRV を渡すこと。
		* sourceWidth/Height は source のフル解像度(タイル数の算出に使う)。
		*/
		void AddPass(RenderGraph& graph, RGTextureSRV source, uint32_t sourceWidth, uint32_t sourceHeight,
			RGTextureHandle chain, uint16_t baseOutputMip, uint16_t numLevels, SpdReduction reduction);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _clearPipeline{};
		rhi::PipelineHandle _pipelines[3]{}; // SpdReduction 順(Average/Min/Max)

		rhi::BufferHandle _atomic{};   // ワークグループ間カウンタ(固定 64 スロット)
		rhi::BufferHandle _scratch{};  // mip6 受け渡し(1 スライス分)
		bool _atomicCleared{ false };
	};
}
