#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>

namespace zen
{
	class SelectionOutlinePass;
	class MeshStatsPass;
	class GizmoPass;
	class ViewAxesPass;

	/**
	* 深度を読まないエディタ HUD(AfterOutput+10 / **全分岐**): 選択アウトライン / メッシュ統計 / トランスフォームギズモ /
	* ワールド座標軸ナビを FinalColor の最前面へ合成する。置き換え表示(Wireframe / DebugView)でも同じノードが走る
	* = どのモードでも「選択が見える・ギズモで操作できる・軸ナビで回せる」。
	* エディタ専用: RenderPipelineDesc.editorOverlays=false の Recipe はこのノードを積まない(DefaultRenderPipelineRecipe)。
	*/
	class EditorHudNode final : public IRenderPipelineNode
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"EditorHud")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit EditorHudNode(const RenderPipelineBuildContext& context);
		~EditorHudNode() override;

		void BuildGraph(RenderPipelineContext& ctx) override;

	private:
		std::unique_ptr<SelectionOutlinePass> _selectionOutlinePass; // 選択アウトライン(r.SelectionOutline)
		std::unique_ptr<MeshStatsPass> _meshStatsPass;               // メッシュ統計オーバーレイ(view 設定 showMeshStats)
		std::unique_ptr<GizmoPass> _gizmoPass;                       // トランスフォームギズモ(desc.showGizmo。表示は TransformGizmo::SetVisible)
		std::unique_ptr<ViewAxesPass> _viewAxesPass;                 // 右上のワールド座標軸ナビ(view 設定 showViewAxes)
	};
}
