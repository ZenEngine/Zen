#include "OutputNode.h"
#include "../PipelineCommon.h"
#include "../InternalProducts.h"
#include "GBufferNode.h"
#include "OutputNode.h"

#include "../../Post/AutoExposurePass.h"
#include "../../Post/TonemapPass.h"
#include <ZnRenderer/PostProcess/PostProcessView.h>
#include <ZnRenderer/PostProcess/ExposureParams.h>
#include "../../Post/FxaaPass.h"
#include "../../Post/ResamplePass.h"
#include "../../Editor/SelectionOutlinePass.h"
#include "../../VisBuffer/MeshletScene.h"
#include <ZnRenderer/FoliageFeature.h>
#include <ZnRenderer/RenderScene.h> // ctx.scene->GetFoliageFeature/GetMeshletScene(不完全型のまま -> は使えない)
#include "../../Editor/GridPass.h"
#include "../../Editor/EditorIconPass.h"
#include "../../Editor/MeshStatsPass.h"
#include "../../Editor/GizmoPass.h"
#include "../../Editor/ViewAxesPass.h"
#include "../../Debug/DebugDrawPass.h"
#include "../../Debug/HistoryDebugPass.h"

#include <ZnRenderer/Pipeline/RenderPipelineContext.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/SkyLightFeature.h>
#include <ZnRenderer/ReflectionProbeFeature.h>
#include <ZnRenderer/RayTracingScene.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRenderCore/IRenderFeature.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnCore/Containers/Span.h>
#include <cmath>
#include <cstdint>
#include <ZnRenderer/RenderViewState.h>

namespace zen
{

	namespace
	{
		// GPU 生成の植生(CPU 側に描画 packet が無い)の選択マスク入力。VisBuffer 経路が有効で選択があるときだけ有効。
		[[nodiscard]] VisBufferSelectionMask MakeVisBufferSelectionMask(RenderPipelineContext& ctx)
		{
			VisBufferSelectionMask mask{};
			if (ctx.scene == nullptr || !ctx.Has<GBufferProduct>() || !ctx.Has<MeshletCullProduct>())
			{
				return mask;
			}
			mask.selectedPickingIds = ctx.scene->GetFoliageFeature().SelectedPickingIds();
			if (mask.selectedPickingIds.empty())
			{
				return mask;
			}
			mask.visBuffer = ctx.Read<GBufferProduct>().visBufferTexture;
			mask.visibleList = ctx.Read<MeshletCullProduct>().cull.visibleList;
			mask.instancesSrv = ctx.scene->GetMeshletScene().InstancesSrv();
			mask.visWidth = ctx.width;
			mask.visHeight = ctx.height;
			return mask;
		}
	}
	void OutputNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		builder.Phase(RenderPhase::BeforeOutput, 0).Branches(RenderBranchMask::Main)
			.Requires<SceneColorProduct>().Requires<SceneDepthProduct>().Requires<DrawListsProduct>().Optional<VelocityProduct>()
			.Optional<GBufferProduct>().Optional<MeshletCullProduct>()
			.Optional<UpscaledColorProduct>()
			.Produces<FinalColorProduct>().ProvidesCapability<IOutputServices>();
	}

	void* OutputNode::QueryCapability(const StringId capability) noexcept
	{
		static const StringId key{ IOutputServices::kCapabilityName };
		return capability == key ? static_cast<IOutputServices*>(this) : nullptr;
	}


	OutputNode::OutputNode(const RenderPipelineBuildContext& context)
		: _device{ context.device }
	{
		_autoExposurePass = std::make_unique<AutoExposurePass>(context.device, context.shaders, context.psoCache);
		_tonemapPass = std::make_unique<TonemapPass>(context.device, context.shaders, context.psoCache);
		_fxaaPass = std::make_unique<FxaaPass>(context.device, context.shaders, context.psoCache);
		_debugDrawPass = std::make_unique<DebugDrawPass>(context.device, context.shaders, context.psoCache);
		_historyDebugPass = std::make_unique<HistoryDebugPass>(context.device, context.shaders, context.psoCache);
		_resamplePass = std::make_unique<ResamplePass>(context.device, context.shaders, context.psoCache);
		if (context.settings.editorOverlays)
		{
			_selectionOutlinePass = std::make_unique<SelectionOutlinePass>(context.device, context.shaders, context.psoCache);
			_gridPass = std::make_unique<GridPass>(context.device, context.shaders, context.psoCache);
			_editorIconPass = std::make_unique<EditorIconPass>(context.device);
			_viewAxesPass = std::make_unique<ViewAxesPass>(context.device, context.shaders, context.psoCache);
			_meshStatsPass = std::make_unique<MeshStatsPass>(context.device, context.shaders, context.psoCache);
			if (context.settings.showGizmo)
			{
				_gizmoPass = std::make_unique<GizmoPass>(context.device, context.shaders, context.psoCache);
			}
		}
	}

	OutputNode::~OutputNode()
	{

	}

	void OutputNode::BuildGraph(RenderPipelineContext& ctx)
	{
		const DrawListsProduct::Type& drawLists{ ctx.Read<DrawListsProduct>() };
		const RGTextureHandle sceneColorIn{ ctx.Read<SceneColorProduct>() };
		const RGTextureHandle sceneDepthIn{ ctx.Read<SceneDepthProduct>() };

		RenderGraph& graph{ ctx.graph };
		RenderView& view{ ctx.view };
		// ---- ここから先は**出力解像度**。内部解像度(ctx.width/height)と違えば、色はアップスケーラの成果
		//      (UpscaledColor)か、無ければバイリニアのフォールバックで出力サイズへ。深度は出力解像度で動く
		//      オーバーレイ(グリッド/アイコン/デバッグ線/履歴検証)の深度テスト用にポイントで揃える。 ----
		const uint32_t width{ ctx.outputWidth };
		const uint32_t height{ ctx.outputHeight };
		const bool upscaled{ ctx.width != width || ctx.height != height };
		RGTextureHandle sceneColor{ sceneColorIn };
		RGTextureHandle sceneDepth{ sceneDepthIn };
		if (upscaled)
		{
			if (!ctx.Has<UpscaledColorProduct>())
			{
				sceneColor = _resamplePass->AddColorPass(graph, sceneColorIn, graph.GetTextureDesc(sceneColorIn).format, width, height);
			}
			sceneDepth = _resamplePass->AddDepthPass(graph, sceneDepthIn, width, height);
		}
		const Span<const DrawPacket> selectionPackets{ drawLists.selection };

		// ---- 露出(AddExposurePasses): Manual = 固定 EV100 / Auto = 自動露出パス + 状態バッファ。 ----
		const ExposureResolution exposure{ ResolveExposure(ctx, sceneColor) };

		// ---- トーンマップ(GT + sRGB OETF): HDR → LDR。α に知覚 luma(FXAA 入力)。 ----
		TonemapParams tonemap{ PostProcessOf(view).Get<TonemapParams>() };
		tonemap.exposure = exposure.manualExposure;
		RGTextureHandle ldrColor{ _tonemapPass->AddPass(graph, sceneColor, width, height, exposure.autoState, tonemap) };

		// ---- FXAA(r.Fxaa): LDR + α luma へ掛ける。グリッド等のエディタ描画は AA 後に乗せて鮮明に保つ。 ----
		if (EffectiveAaMode(view) == AaMode::Fxaa)
		{
			ldrColor = _fxaaPass->AddPass(graph, ldrColor, width, height);
		}

		// ---- エディタ床グリッド: tonemap 後の LDR へ Y=0 平面のグリッドを深度テスト付きで
		//      合成する。HDR 段だと exposure×トーンマップで線が飽和するため、あえてここで乗せる。
		//      ON/OFF の真実は view 設定(showGrid)のみ(CVar は持たない)。 ----
		if (_gridPass != nullptr && view.Settings().showGrid)
		{
			ldrColor = _gridPass->AddPass(graph, ldrColor, sceneDepth, view, GridSettings{});
		}

		// ---- エディタ開発アイコン(ライト/プローブ等のビルボード): LDR へ深度テスト付き(PS 手動)で
		//      合成する。ON/OFF の真実は view 設定(showEditorIcons)= OFF なら未収集で空 span。 ----
		if (_editorIconPass != nullptr)
		{
			ldrColor = _editorIconPass->AddPass(graph, ldrColor, sceneDepth, view, drawLists.editorIcon);
		}

		// ---- メッシュ統計オーバーレイ: 表示中メッシュの TRI/VTX/UV を S2H で左上へ印字する。 ----
		// ON/OFF と値の真実は view 設定(showMeshStats + meshStats*)のみ(CVar は持たない)。
		if (_meshStatsPass != nullptr && view.Settings().showMeshStats)
		{
			ldrColor = _meshStatsPass->AddPass(graph, ldrColor,
				view.Settings().meshStatsTriangleCount, view.Settings().meshStatsVertexCount,
				view.Settings().meshStatsUvChannelCount);
		}

		// ---- デバッグ描画(DebugDrawQueue): ライン群を LDR へ乗せる。キューが空なら no-op。 ----
		// CVar は持たない(積まれた線分の有無がそのままトグル)。深度テストは線分ごとに PS で手動。
		// チャネル=シーン識別値(scene 固有の線分は自シーンのビューにだけ出る)。
		ldrColor = _debugDrawPass->AddPass(graph, ldrColor, sceneDepth, view,
			reinterpret_cast<uint64_t>(ctx.scene));

		// ---- 選択アウトライン(r.SelectionOutline): 選択メッシュの縁取りを LDR へ合成(ギズモの下)。 ----
		// HasSelection ゲートは mask 構築側(選択なし = SelectionMask リスト未収集 = 空 span で no-op)。
		if (_selectionOutlinePass != nullptr && GCVarSelectionOutline.Get() != 0)
		{
			const VisBufferSelectionMask visMask{ MakeVisBufferSelectionMask(ctx) };
			ldrColor = _selectionOutlinePass->AddPass(graph, ldrColor, selectionPackets, view, &visMask);
		}

		// ---- トランスフォームギズモ: Update(ホバー/ドラッグ解決)+ ハンドル描画を LDR の最前面へ。 ----
		// 表示は選択連動(EngineLoop が選択セット受信時に SetVisible/SetPosition)。
		if (_gizmoPass != nullptr)
		{
			ldrColor = _gizmoPass->AddPass(graph, ldrColor, view);
		}

		// ---- ワールド座標軸ナビ: カメラ回転に追従する ±XYZ の軸表示を右上の最前面へ。 ----
		// ON/OFF の真実は view 設定(showViewAxes)のみ(CVar は持たない)。
		if (_viewAxesPass != nullptr && view.Settings().showViewAxes)
		{
			ldrColor = _viewAxesPass->AddPass(graph, ldrColor, view);
		}

		// ---- 履歴バッファ検証(r.HistoryDebug): LDR へテンポラル蓄積を適用する(基盤の動作確認用)。 ----
		// mode 1 = 残像(prev が前フレームである証明)、mode 2 = 再投影蓄積(prevViewProj の証明)。
		const int32_t historyDebugMode{ GCVarHistoryDebug.Get() };
		if (historyDebugMode != 0)
		{
			ldrColor = _historyDebugPass->AddPass(graph, view, ldrColor, sceneDepth, historyDebugMode,
				ctx.state.historyDebugHistory);
		}

		ctx.Write<FinalColorProduct>(ldrColor);
	}

	IOutputServices::ExposureResolution OutputNode::ResolveExposure(RenderPipelineContext& ctx, const RGTextureHandle sceneColorIn)
	{
		// ---- 露出: view の ExposureParams が真実。Manual は自動露出パスを積まず固定 EV100、
		//      Auto はグローバル r.AutoExposure が全体スイッチ(無効時はマニュアル露出フォールバック)。
		//      結果は呼び出しごとの値(ノードのパス設定には書かない = view ごとに違う露出を持てる)。 ----
		ExposureResolution result{};
		const PostProcessSnapshot& pp{ PostProcessOf(ctx.view) };
		result.manualExposure = pp.Get<TonemapParams>().exposure;
		const ExposureParams& viewExposure{ pp.Get<ExposureParams>() };
		if (viewExposure.mode == ExposureMode::Manual)
		{
			// **物理 EV100** で書かれた設定値なので、自動露出と同じく計測空間へ落としてから露出へ。
			// 変換も自動露出と同じ ExposureFromEv100(middleGray 基準)を通す = Auto/Manual が一致する。
			result.manualExposure = ExposureFromEv100(PhysicalEv100ToMeasurement(viewExposure.manualEV100));
			return result;
		}
		if (GCVarAutoExposure.Get() == 0)
		{
			return result;
		}
		AutoExposureParams settings{ pp.Get<AutoExposureParams>() };
		settings.exposureCompensation += GCVarExposureCompensation.Get(); // 開発用の EV 差分(既定 0。Volume の補正を消さない)
		// カメラカット/シーン差し替え(履歴世代の変化)では適応をやり直す(色履歴と同じ世代で一括無効化)。
		ctx.state.ResetAutoExposureIfEpochChanged(ctx.view.TemporalEpoch());
		result.autoState = _autoExposurePass->AddPasses(ctx.graph, sceneColorIn, ctx.state.autoExposure, settings);
		return result;
	}

	RGTextureHandle OutputNode::AddReplacementOverlayPasses(RenderPipelineContext& ctx, RGTextureHandle ldrColor,
		const Span<const DrawPacket> selection)
	{

		// 置き換え表示(バッファ可視化/ワイヤフレーム)にも選択・操作系のオーバーレイを乗せる
		// (どのモードでも「選択が見える・ギズモで操作できる・軸ナビで回せる」を保つ)。
		// 深度を読むオーバーレイ(グリッド/アイコン/デバッグ線)は積まない — 深度 SRV の Read が
		// 可視化モードの参照カウントカリング(表示に寄与しないパスの自動削除)を壊すため。
		RenderGraph& graph{ ctx.graph };
		RenderView& view{ ctx.view };
		if (_selectionOutlinePass != nullptr && GCVarSelectionOutline.Get() != 0)
		{
			const VisBufferSelectionMask visMask{ MakeVisBufferSelectionMask(ctx) };
			ldrColor = _selectionOutlinePass->AddPass(graph, ldrColor, selection, view, &visMask);
		}
		if (_gizmoPass != nullptr)
		{
			ldrColor = _gizmoPass->AddPass(graph, ldrColor, view);
		}
		if (_viewAxesPass != nullptr && view.Settings().showViewAxes)
		{
			ldrColor = _viewAxesPass->AddPass(graph, ldrColor, view);
		}
		if (_meshStatsPass != nullptr && view.Settings().showMeshStats)
		{
			ldrColor = _meshStatsPass->AddPass(graph, ldrColor,
				view.Settings().meshStatsTriangleCount, view.Settings().meshStatsVertexCount,
				view.Settings().meshStatsUvChannelCount);
		}
		return ldrColor;
	}

}
