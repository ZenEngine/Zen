#pragma once
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Containers/Span.h>

namespace zen
{
	class RenderGraph;
	class RenderView;
	class PsoCache;
	class ShaderLibrary;

	/** WireframePass::AddPass の成果(color = 最終 LDR、depth = ソリッド深度。ピッキングが読む)。 */
	struct WireframeOutput final
	{
		RGTextureHandle color{};
		RGTextureHandle depth{};
	};

	/**
	* ワイヤフレーム表示(ViewMode::Wireframe)。2 パス構成:
	*   1. ソリッド深度プリパス(全ジオメトリを fill=solid で自前 reverse-Z 深度へ)
	*   2. 線描画(raster.wireframe の set-once PSO・深度 GreaterEqual)= 隠線は面に隠される
	* 最終出力を**置き換える**(ライティング/ポストのパスは積まれない=RenderPipeline が早期 return)。
	* ソリッド深度は GPU ピッキング(ID ラスタの depth EQUAL)がそのまま使える。
	*/
	class WireframePass final
	{
	public:
		WireframePass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~WireframePass();

		WireframePass(const WireframePass&) = delete;
		WireframePass& operator=(const WireframePass&) = delete;

		/** ワイヤフレーム描画を graph へ積み、LDR 出力とソリッド深度のハンドルを返す。 */
		[[nodiscard]] WireframeOutput AddPass(RenderGraph& graph, Span<const DrawPacket> packets,
			RenderView& view);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{};      // 線描画(raster.wireframe・GreaterEqual)
		rhi::PipelineHandle _depthPipeline{}; // ソリッド深度プリパス(色なし・Greater/書き込み)
	};
}
