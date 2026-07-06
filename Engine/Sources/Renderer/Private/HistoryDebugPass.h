#pragma once
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>
#include <unordered_map>

namespace zen
{
	class RenderGraph;
	class RenderView;
	class ShaderLibrary;

	/**
	* 履歴バッファ基盤(HistoryTexture + PerView の前フレーム行列)の検証用デバッグパス(r.HistoryDebug)。
	*   mode 1 (Accumulate)           : 同一ピクセルの単純蓄積。カメラ移動で残像が流れれば
	*                                   prev が「前フレームの内容」であることの証明。
	*   mode 2 (ReprojectedAccumulate): 深度 + prevViewProj で再投影して蓄積。静的シーンを旋回しても
	*                                   蓄積がジオメトリに固定されれば prev 行列の正しさの証明。
	* 無効時はパスも履歴確保も発生しない(= コストゼロ)。
	*
	* 履歴は視点依存リソースのため、RenderView::ViewId() をキーにビューごとに HistoryTexture を保持する
	* (マルチビューポートで履歴が混線しない)。ビューポート破棄時のエントリ削除は未実装(デバッグ用の割り切り)。
	*/
	class HistoryDebugPass final
	{
	public:
		HistoryDebugPass(rhi::Device& device, ShaderLibrary& shaders);
		~HistoryDebugPass();

		HistoryDebugPass(const HistoryDebugPass&) = delete;
		HistoryDebugPass& operator=(const HistoryDebugPass&) = delete;

		/**
		* sceneColor(LDR)へテンポラル蓄積を適用した結果(履歴 cur)を返す。
		* view は ViewId/FrameIndex/ViewConstants 設定済みであること(mode 2 は b1 の prevViewProj を読む)。
		*/
		[[nodiscard]] RGTextureHandle AddPass(RenderGraph& graph, const RenderView& view,
			RGTextureHandle sceneColor, RGTextureHandle sceneDepth, int32_t mode);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{};

		// ビューごとの履歴(キー = RenderView::ViewId())。HistoryTexture が物理 2 枚とパリティを管理する。
		std::unordered_map<uint64_t, HistoryTexture> _histories{};
	};
}
