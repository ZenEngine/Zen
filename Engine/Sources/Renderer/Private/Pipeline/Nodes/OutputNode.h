#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPipelineCapabilities.h>
#include <ZnRenderer/Pipeline/RenderPipelineCapabilities.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <memory>

namespace zen
{
	class AutoExposurePass;
	class TonemapPass;
	class FxaaPass;
	class SelectionOutlinePass;
	class GridPass;
	class EditorIconPass;
	class MeshStatsPass;
	class DebugDrawPass;
	class GizmoPass;
	class ViewAxesPass;
	class HistoryDebugPass;
	class ResamplePass;

	/**
	* 出力(BeforeOutput): 露出 → トーンマップ → FXAA → エディタオーバーレイ(グリッド/アイコン/統計/デバッグ線/
	* 選択アウトライン/ギズモ/軸ナビ/履歴検証)。finalColor(LDR)を確定する。
	* 露出解決/置き換え表示のオーバーレイ合成は能力 IOutputServices として提供する(Wireframe/DebugView/Collect が
	* 具象型ではなく能力で引く = Recipe で Output を差し替えても同じ能力を提供すれば動く)。
	*/
	class OutputNode final : public IRenderPipelineNode, public IOutputServices
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"Output")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit OutputNode(const RenderPipelineBuildContext& context);
		~OutputNode() override;

		void BuildGraph(RenderPipelineContext& ctx) override;
		[[nodiscard]] void* QueryCapability(StringId capability) noexcept override;

		[[nodiscard]] TonemapPass& Tonemap() noexcept { return *_tonemapPass; }
		[[nodiscard]] AutoExposurePass& AutoExposure() noexcept { return *_autoExposurePass; }

		//--- IOutputServices ---
		[[nodiscard]] ExposureResolution ResolveExposure(RenderPipelineContext& ctx, RGTextureHandle sceneColor) override;
		[[nodiscard]] RGTextureHandle AddReplacementOverlayPasses(RenderPipelineContext& ctx, RGTextureHandle ldrColor,
			Span<const DrawPacket> selection) override;
		[[nodiscard]] bool HasSelectionOutline() const noexcept override { return _selectionOutlinePass != nullptr; }
		[[nodiscard]] bool HasEditorIcons() const noexcept override { return _editorIconPass != nullptr; }

	private:
		rhi::Device& _device;
		std::unique_ptr<AutoExposurePass> _autoExposurePass; // 自動露出(r.AutoExposure で切り替え)
		std::unique_ptr<TonemapPass> _tonemapPass;           // トーンマップ(ACES 2.0 + sRGB OETF)
		std::unique_ptr<FxaaPass> _fxaaPass;                 // FXAA(r.AA=2。トーンマップ後の LDR へ)
		std::unique_ptr<SelectionOutlinePass> _selectionOutlinePass; // 選択アウトライン(r.SelectionOutline)。エディタ専用
		std::unique_ptr<GridPass> _gridPass;                 // エディタ床グリッド(view 設定 showGrid)
		std::unique_ptr<EditorIconPass> _editorIconPass;     // エディタ開発アイコン(view 設定 showEditorIcons)
		std::unique_ptr<MeshStatsPass> _meshStatsPass;       // メッシュ統計オーバーレイ(view 設定 showMeshStats)
		std::unique_ptr<DebugDrawPass> _debugDrawPass;       // デバッグ描画フラッシュ(DebugDrawQueue のライン群)
		std::unique_ptr<GizmoPass> _gizmoPass;               // トランスフォームギズモ(表示は TransformGizmo::SetVisible)
		std::unique_ptr<ViewAxesPass> _viewAxesPass;         // 右上のワールド座標軸ナビ(view 設定 showViewAxes)
		std::unique_ptr<HistoryDebugPass> _historyDebugPass; // 履歴バッファ検証(r.HistoryDebug)
		std::unique_ptr<ResamplePass> _resamplePass;         // 内部 → 出力解像度(アップスケーラ不在時のフォールバック + 深度)
	};
}
