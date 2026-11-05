#pragma once
#include <ZnRenderer/Pipeline/LdrOutput.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>

namespace zen
{
	class MeshletStats;
	class RenderGraph;
	class PsoCache;
	class ShaderLibrary;

	/**
	* マイクロポリゴンの描画量の表(`stats.MicroPoly`)。メッシュレットの集計(MeshletStats)の直近の 1 フレームを、
	* S2H ミニフォントで画面の右上へ表として印字し、tonemap 後の LDR へプリマルチプライドアルファで合成する(MicroPolyStats.slang)。
	* 表示するビュー(主ビュー / 影)の真実はコンソールのコマンド(MeshletStats::CurrentOverlayView)。Docs/Design/MeshletHierarchyCull.md §11。
	*/
	class MicroPolyStatsPass final
	{
	public:
		static constexpr uint32_t kMaxSections{ 6 }; // MicroPolyStats.slang の kMicroPolySections と同じ

		MicroPolyStatsPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~MicroPolyStatsPass();

		MicroPolyStatsPass(const MicroPolyStatsPass&) = delete;
		MicroPolyStatsPass& operator=(const MicroPolyStatsPass&) = delete;

		/** 表を graph へ積み、合成後の LDR(入力と同じハンドル)を返す。表示が off なら何も積まずに入力を返す。 */
		[[nodiscard]] RGTextureHandle AddPass(RenderGraph& graph, RGTextureHandle ldrColor, const MeshletStats& stats,
			uint32_t width, uint32_t height);

	private:
		rhi::Device& _device;
		LdrPipelines _pipeline{}; // 描く先(FinalColor)の形式で選ぶ
	};
}
