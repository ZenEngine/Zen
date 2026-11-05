#pragma once
#include <ZnRenderer/Pipeline/LdrOutput.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>

namespace zen
{
	class RenderGraph;
	class RenderView;
	class PsoCache;
	class ShaderLibrary;
	struct TerrainBrushPreview;
	struct TerrainWorldDataGpu;

	/**
	* 地形ブラシの円をシーン深度から地表へ描くフルスクリーンパス(TerrainBrushRing.slang)。tonemap 後の LDR へ
	* プリマルチプライドアルファで合成する(床グリッドと同じ段)。円は地形の WorldData 高さと一致する画素だけに出る
	* = 今フレームの地表に沿う(読み戻し不要)。
	*/
	class TerrainBrushRingPass final
	{
	public:
		TerrainBrushRingPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~TerrainBrushRingPass();

		TerrainBrushRingPass(const TerrainBrushRingPass&) = delete;
		TerrainBrushRingPass& operator=(const TerrainBrushRingPass&) = delete;

		/** worldData = 地形の WorldData(entity の平行移動込み)。合成後の LDR(入力と同じハンドル)を返す。 */
		[[nodiscard]] RGTextureHandle AddPass(RenderGraph& graph, RGTextureHandle sceneColor, RGTextureHandle sceneDepth,
			RenderView& view, const TerrainBrushPreview& preview, const TerrainWorldDataGpu& worldData);

	private:
		rhi::Device& _device;
		LdrPipelines _pipeline{}; // 描く先(FinalColor)の形式で選ぶ
	};
}
