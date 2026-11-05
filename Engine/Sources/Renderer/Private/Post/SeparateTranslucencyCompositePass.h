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
	* 分離半透明の合成(Docs/Design/TranslucencyPass.md §10)。Translucent ノードが別の層へ描いた半透明
	* (rgb = premultiplied 色 / a = 透過率。SeparateTranslucencyProduct)を、DOF / モーションブラーの後・Bloom の前に
	* scene × a + rgb で重ねた新しいシーンカラーを返す(ポストの出力は UAV 専用で RTV が無いためコンピュートで合成する)。
	*/
	class ZNRENDERER_API SeparateTranslucencyCompositePass final
	{
	public:
		SeparateTranslucencyCompositePass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~SeparateTranslucencyCompositePass();

		SeparateTranslucencyCompositePass(const SeparateTranslucencyCompositePass&) = delete;
		SeparateTranslucencyCompositePass& operator=(const SeparateTranslucencyCompositePass&) = delete;

		/** sceneColor と layer(同じ解像度)から合成済みの新しいシーンカラー(RGBA16F・UAV|SRV)を返す。layer が無効なら sceneColor をそのまま返す。 */
		[[nodiscard]] RGTextureHandle AddPass(RenderGraph& graph, RGTextureHandle sceneColor, RGTextureHandle layer,
			uint32_t width, uint32_t height);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{};
	};
}
