#pragma once
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>

namespace zen
{
	class DirectionalLightFeature;
	class PsoCache;
	class RenderGraph;
	class RenderView;
	class ShaderLibrary;
	class SkyAtmosphereFeature;
	class SkyLightFeature;

	/**
	* 大気散乱のパス群(LUT 生成 CS ×4 → フルスクリーン合成)。ビュー非依存の LUT(透過率 / 多重散乱)はシーンの永続テクスチャで、
	* 大気の組成が変わったときだけ積む。ビュー依存の LUT(スカイビュー / 大気遠近)はトランジェント(ビューごと・毎フレーム)。
	* 合成は premultiplied alpha ブレンド。SkyRenderer が所有する。入出力は sceneColor / sceneDepth(呼び手が引数で渡して受け取る)。
	* PSO は SkyAtmosphereFeature が持つ(このクラスは持たない)。
	*/
	class SkyAtmosphereRenderer final
	{
	public:
		SkyAtmosphereRenderer(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);

		struct Output final
		{
			RGTextureHandle sceneColor{};        // スカイ合成後のシーンカラー
			RGTextureHandle transmittanceLut{};  // 雲パスが太陽色の減衰に読む
			RGTextureHandle aerialPerspectiveLut{}; // 雲パスが大気減光/散乱に読む
		};

		/**
		* sceneColor へスカイを合成した新ハンドルと LUT を返す。directionalLights は太陽方向の連動用
		* (null 可。useDirectionalLightAsSun 時に先頭ライトを使う)。
		* 透過率 LUT と多重散乱 LUT は sky が持つ永続テクスチャ(ビュー非依存)で、大気の組成が変わったときだけ積む。
		*/
		[[nodiscard]] Output AddPasses(RenderGraph& graph, const SkyAtmosphereFeature& sky,
			const DirectionalLightFeature* directionalLights, SkyLightFeature* skyLight, RenderView& view,
			RGTextureHandle sceneColor, RGTextureHandle sceneDepth);

	private:
		rhi::Device& _device;
	};
}
