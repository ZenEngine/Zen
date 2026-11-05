#pragma once
#include <ZnRenderer/Pipeline/LdrOutput.h>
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
	* メッシュ統計オーバーレイ(アセットプレビュー窓)。ポリゴン数/頂点数/UV チャネル数を
	* S2H ミニフォントで左上へ印字し、tonemap 後の LDR へプリマルチプライドアルファで合成する
	* (MeshStats.slang)。ON/OFF と値の真実は view 設定(RenderViewSettings.showMeshStats + meshStats*)。
	* プレビュー窓は ImGui が使えない(プロセスに 1 コンテキスト=メイン窓専用)ため GPU 印字で出す。
	*/
	class MeshStatsPass final
	{
	public:
		MeshStatsPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~MeshStatsPass();

		MeshStatsPass(const MeshStatsPass&) = delete;
		MeshStatsPass& operator=(const MeshStatsPass&) = delete;

		/** 統計印字を graph へ積み、合成後の LDR(入力と同じハンドル)を返す。 */
		[[nodiscard]] RGTextureHandle AddPass(RenderGraph& graph, RGTextureHandle ldrColor,
			uint32_t triangleCount, uint32_t vertexCount, uint32_t uvChannelCount);

	private:
		rhi::Device& _device;
		LdrPipelines _pipeline{}; // 描く先(FinalColor)の形式で選ぶ
	};
}
