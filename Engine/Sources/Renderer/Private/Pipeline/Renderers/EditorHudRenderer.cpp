#include "EditorHudRenderer.h"
#include "../PipelineCommon.h"
#include "../FrameBlackboardTypes.h"

#include "../../Editor/SelectionOutlinePass.h"
#include "../../Editor/MeshStatsPass.h"
#include "../../Editor/GizmoPass.h"
#include "../../Editor/ViewAxesPass.h"
#include "../../VisBuffer/MeshletScene.h"
#include <ZnRenderer/FoliageFeature.h>
#include <ZnRenderer/RenderScene.h> // ctx.scene->GetFoliageFeature/GetMeshletScene(不完全型のまま -> は使えない)

#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnCore/Containers/Span.h>

namespace zen
{
	namespace
	{
		// GPU 生成の植生(CPU 側に描画 packet が無い)の選択マスク入力。VisBuffer 経路が有効で選択があるときだけ有効
		// (置き換え表示の分岐では GBuffer/MeshletCull が無い = 無効のまま)。
		[[nodiscard]] VisBufferSelectionMask MakeVisBufferSelectionMask(RenderFrame& ctx)
		{
			VisBufferSelectionMask mask{};
			const FrameGBuffer* const gbuffer{ ctx.blackboard.TryGet<FrameGBuffer>() };
			const FrameMeshletCull* const meshletCull{ ctx.blackboard.TryGet<FrameMeshletCull>() };
			if (ctx.scene == nullptr || gbuffer == nullptr || meshletCull == nullptr) // ワイヤ表示は G-Buffer を作らない
			{
				return mask;
			}
			mask.selectedPickingIds = ctx.scene->GetFoliageFeature().SelectedPickingIds();
			if (mask.selectedPickingIds.empty())
			{
				return mask;
			}
			mask.visBuffer = gbuffer->visBufferTexture;
			mask.visibleList = meshletCull->cull.visibleList;
			mask.instancesSrv = ctx.scene->GetMeshletScene().InstancesSrv();
			mask.meshesSrv = ctx.scene->GetMeshletScene().MeshesSrv();
			mask.visWidth = ctx.width;
			mask.visHeight = ctx.height;
			return mask;
		}
	}

	EditorHudRenderer::EditorHudRenderer(const RenderPipelineBuildContext& context)
	{
		_selectionOutlinePass = std::make_unique<SelectionOutlinePass>(context.device, context.shaders, context.psoCache);
		_meshStatsPass = std::make_unique<MeshStatsPass>(context.device, context.shaders, context.psoCache);
		_viewAxesPass = std::make_unique<ViewAxesPass>(context.device, context.shaders, context.psoCache);
		if (context.settings.showGizmo)
		{
			_gizmoPass = std::make_unique<GizmoPass>(context.device, context.shaders, context.psoCache);
		}
	}

	EditorHudRenderer::~EditorHudRenderer()
	{

	}

	void EditorHudRenderer::AddPasses(RenderFrame& ctx)
	{
		RenderGraph& graph{ ctx.graph };
		RenderView& view{ ctx.view };
		const FrameDrawLists& drawLists{ ctx.blackboard.Get<FrameDrawLists>() };
		RGTextureHandle ldrColor{ ctx.blackboard.Get<FrameFinalOutput>().color };

		// ---- 選択アウトライン(r.SelectionOutline): 選択メッシュの縁取りを LDR へ合成(ギズモの下)。 ----
		// HasSelection ゲートは mask 構築側(選択なし = SelectionMask リスト未収集 = 空 span で no-op)。
		if (GCVarSelectionOutline.Get() != 0)
		{
			const VisBufferSelectionMask visMask{ MakeVisBufferSelectionMask(ctx) };
			ldrColor = _selectionOutlinePass->AddPass(graph, ldrColor, drawLists.selection, view, &visMask);
		}

		// ---- メッシュ統計オーバーレイ: 表示中メッシュの TRI/VTX/UV を S2H で左上へ印字する。 ----
		// ON/OFF と値の真実は view 設定(showMeshStats + meshStats*)のみ(CVar は持たない)。
		if (view.GetSettings().showMeshStats)
		{
			ldrColor = _meshStatsPass->AddPass(graph, ldrColor,
				view.GetSettings().meshStatsTriangleCount, view.GetSettings().meshStatsVertexCount,
				view.GetSettings().meshStatsUvChannelCount);
		}

		// ---- トランスフォームギズモ: Update(ホバー/ドラッグ解決)+ ハンドル描画を LDR の最前面へ。 ----
		// 表示は選択連動(EngineLoop が選択セット受信時に SetVisible/SetPosition)。
		if (_gizmoPass != nullptr)
		{
			ldrColor = _gizmoPass->AddPass(graph, ldrColor, view);
		}

		// ---- ワールド座標軸ナビ: カメラ回転に追従する ±XYZ の軸表示を右上の最前面へ。 ----
		// ON/OFF の真実は view 設定(showViewAxes)のみ(CVar は持たない)。
		if (view.GetSettings().showViewAxes)
		{
			ldrColor = _viewAxesPass->AddPass(graph, ldrColor, view);
		}

		ctx.blackboard.Get<FrameFinalOutput>().color = ldrColor;
	}
}
