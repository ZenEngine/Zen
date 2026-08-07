#pragma once
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>

namespace zen
{
	class RenderGraph;
	class RenderView;
	class PsoCache;
	class ShaderLibrary;

	/**
	* HDR 環境マップ(cooked TextureCube)の背景パス。ジオメトリの無い画素(reverse-Z 深度 = 0)だけを
	* 視線方向でキューブから直接サンプルし、HDR シーンカラーへ書く(EnvironmentBackground.slang)。
	* IBL(SkyLightFeature の equirect キャプチャ)とソースを共有する=映り込みと背景が一致する。
	* 有効化はシーン単位: SkyLightFeature::SetEquirectSource が設定されていると RenderPipeline が
	* 大気散乱の代わりにこのパスを積む(アセットプレビューの環境表示が最初の乗り手)。
	*/
	class EnvironmentBackgroundPass final
	{
	public:
		EnvironmentBackgroundPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~EnvironmentBackgroundPass();

		EnvironmentBackgroundPass(const EnvironmentBackgroundPass&) = delete;
		EnvironmentBackgroundPass& operator=(const EnvironmentBackgroundPass&) = delete;

		/**
		* 背景を graph へ積み、合成後の HDR シーンカラー(入力と同じリソース)を返す。
		* cubeSrv は SRV 状態で安定な永続キューブ(TextureCube ビュー)の bindless index であること。
		*/
		[[nodiscard]] RGTextureHandle AddPass(RenderGraph& graph, RGTextureHandle sceneColor,
			RGTextureHandle sceneDepth, uint32_t cubeSrv, RenderView& view);

		/**
		* ニュートラルな暗い縦グラデーション背景(スタジオのバックドロップ相当)を積む。
		* サムネイル/プレビュー(RenderPipelineDesc::environmentBackground = false)用:
		* 環境は IBL にだけ使い、背景は無地にして被写体のシルエットを立てる。
		*/
		[[nodiscard]] RGTextureHandle AddGradientPass(RenderGraph& graph, RGTextureHandle sceneColor,
			RGTextureHandle sceneDepth, RenderView& view);

	private:
		[[nodiscard]] RGTextureHandle AddPassInternal(RenderGraph& graph, RGTextureHandle sceneColor,
			RGTextureHandle sceneDepth, uint32_t cubeSrv, RenderView& view, rhi::PipelineHandle pipeline,
			const char8_t* passName);

		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{};         // TextureCube 版(cooked TextureCubeAsset)
		rhi::PipelineHandle _gradientPipeline{}; // 無地グラデーション版(サムネイル/プレビュー)
	};
}
