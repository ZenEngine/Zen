#pragma once
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnCore/Containers/Span.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>

namespace zen
{
	class RenderGraph;
	class RenderView;

	/**
	* HDR シーンカラー(SceneColorHdr)のフォーマット単一定義。RenderPipeline のターゲット生成と
	* 半透明 forward PSO(MaterialShaderCache)が共有する(ターゲット/PSO の不一致防止)。
	*/
	inline constexpr rhi::TextureFormat kSceneColorHdrFormat{ rhi::TextureFormat::R16G16B16A16_Float };

	/**
	* 半透明 forward パス(TranslucencyPass.md)。スカイ/雲の**後**・TAA の**前**の HDR 段で、
	* Translucent リスト(遠→手前ソート済み。PSO/b1 は packet が運ぶ = GBuffer リストと同じ規約)を
	* SceneColorHdr へ合成する。深度は read-only(テストのみ・書き込み無し)。
	* パスは提出元(メッシュ/VFX)を知らない: 責務はターゲット結線と実行だけ。
	*/
	class TranslucentPass final
	{
	public:
		explicit TranslucentPass(rhi::Device& device) : _device{ device } {}

		TranslucentPass(const TranslucentPass&) = delete;
		TranslucentPass& operator=(const TranslucentPass&) = delete;

		/**
		* 半透明合成を graph へ積み、合成後の SceneColor ハンドルを返す。`packets` は Translucent
		* リスト(graph フレームメモリ上・ソート済み)。空なら何もしない(sceneColor をそのまま返す)。
		* oceanCopyColor/Depth = 海洋 forward の不透明シーンコピー(有効なら PS 読みを宣言 =
		* コピー CS → このパスの遷移がグラフ内で張られる。packet 側は bindless の安定 SRV で読む)。
		*/
		[[nodiscard]] RGTextureHandle AddPass(RenderGraph& graph, RGTextureHandle sceneColor,
			RGTextureHandle sceneDepth, RenderView& view, Span<const DrawPacket> packets,
			RGTextureHandle oceanCopyColor = {}, RGTextureHandle oceanCopyDepth = {});

	private:
		rhi::Device& _device; // パス定数(b2)の upload
	};
}
