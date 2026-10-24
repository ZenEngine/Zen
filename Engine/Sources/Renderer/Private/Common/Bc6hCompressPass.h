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

	/**
	* リアルタイム BC6H(UF16)圧縮パス。HDR キューブ(プローブ/スカイのプリフィルタ結果等)を
	* GPU 上で BC6H へ圧縮する(VRAM とサンプル帯域が RGBA16F 比 1/8)。one-shot 用途前提
	* (プローブ再キャプチャ時のみ実行 = 毎フレームコストなし)。
	*
	* BC フォーマットは UAV に書けないため 3 段構成:
	*   圧縮 CS(1 スレッド = 4×4 ブロック → uint4 ブロックテクスチャ)
	*   → CopyTextureToBuffer(ステージング)
	*   → CopyBufferToTexture(実 BC6H テクスチャの mip/face へ)
	* ブロックテクスチャ(W/4 × H/4 の R32G32B32A32)と BC6H mip はコピーフットプリントが一致する
	* (行数 = H/4・行サイズ = W/4×16B)ため、レイアウト変換なしで流し込める。
	*
	* アルゴリズムの出典は Bc6hCompress.slang 冒頭(Narkowicz, GDC2016 / MIT)。
	*/
	class ZNRENDERER_API Bc6hCompressPass final
	{
	public:
		Bc6hCompressPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~Bc6hCompressPass();

		Bc6hCompressPass(const Bc6hCompressPass&) = delete;
		Bc6hCompressPass& operator=(const Bc6hCompressPass&) = delete;

		/**
		* srcCube(グラフ内・RGBA16F・numMips × 6 面)の全 face×mip を圧縮し、永続 BC6H キューブ
		* dstCube(Bc6HRgb_Ufloat・同寸・ShaderResource|CopyDestination)へ書き込むパス群を積む。
		* **全 mip が 4px 以上であること**(BC ブロックに満たない mip は作らない契約。check で検証)。
		* highQuality = 2 パーティションモードも試す(one-shot なら常用推奨)。
		*/
		/** 返り値 = import 済み dstCube のグラフハンドル(同グラフ内で読む場合はこれを使う。二重 import 禁止)。 */
		RGTextureHandle AddCubeCompressPasses(RenderGraph& graph, RGTextureHandle srcCube,
			rhi::TextureHandle dstCube, uint32_t cubeSize, uint32_t numMips, bool highQuality);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{};
	};
}
