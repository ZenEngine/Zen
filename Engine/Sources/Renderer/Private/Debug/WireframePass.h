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

	/** WireframePass::AddPass の成果(color = 最終 LDR)。 */
	struct WireframeOutput final
	{
		RGTextureHandle color{};
	};

	/**
	* ワイヤフレーム表示(ViewMode::Wireframe)。線描画 1 パス(raster.wireframe の set-once PSO・
	* 深度テストなし)= 透視型(面に隠れる線も描く=DCC の素のワイヤ表示)。
	* 最終出力を**置き換える**(ライティング/ポストのパスは積まれない=RenderPipeline が早期 return)。
	* クリック選択は PickingPass の wireframeLines モード(ID ラインラスタ+近傍探索)が担う=
	* 面ではなく線そのものに当たる。
	*/
	class WireframePass final
	{
	public:
		WireframePass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~WireframePass();

		WireframePass(const WireframePass&) = delete;
		WireframePass& operator=(const WireframePass&) = delete;

		/** ワイヤフレーム描画を graph へ積み、LDR 出力のハンドルを返す。 */
		[[nodiscard]] WireframeOutput AddPass(RenderGraph& graph, Span<const DrawPacket> packets,
			RenderView& view);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{}; // 線描画(raster.wireframe・深度テストなし)
	};
}
