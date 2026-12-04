#include "PipelineSteps.h"
#include "PipelineCommon.h"
#include "FrameBlackboardTypes.h"
#include "../Editor/PickingPass.h"
#include "../VisBuffer/MeshletScene.h"

#include "../Debug/WireframePass.h"
#include "../GBuffer/DecalPass.h"
#include "../Lighting/SSAOPass.h"
#include "../Lighting/CircularOccluderAoPass.h"
#include "../Post/VelocityPass.h"

#include <ZnRenderer/MaterialSystem.h> // デカールのマテリアルのパラメータバッファ
#include <ZnRenderer/PostProcess/MotionBlurParams.h>
#include <ZnRenderer/PostProcess/PostProcessView.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <algorithm>
#include <cstdint>

namespace zen
{
	void AddWireframe(RenderFrame& frame, WireframePass& pass, const PickingPass* const picking)
	{
		const FrameDrawLists& drawLists{ frame.blackboard.Get<FrameDrawLists>() };
		const WireframeOutput wireframe{ pass.AddPass(frame.graph, drawLists.wireframe, frame.view) };
		// クリック選択(GPU ピッキング): ワイヤ表示向けのピックパス(面ではなく線そのものに当てる)。
		if (picking != nullptr)
		{
			// 面ではなく**線そのもの**に当てる(wireframeLines = ID ラインラスタ + 自前深度 + 近傍探索)。
			// メッシュレット直引きは不要(ワイヤ収集は全インスタンス legacy 提出)。
			picking->AddPasses(frame.graph, frame.state.picking, frame.outputWidth, frame.outputHeight, drawLists.picking,
				RGTextureHandle{}, frame.view, RGTextureHandle{}, RGBufferHandle{}, 0, /*wireframeLines=*/true);
		}
		// 選択アウトライン / ギズモ / 軸ナビは EditorHud が全分岐共通で finalColor へ乗せる。
		frame.blackboard.Create<FrameFinalOutput>().color = wireframe.color;
	}

	void AddPicking(RenderFrame& frame, const PickingPass& pass)
	{
		const FrameGBuffer& gbuffer{ frame.blackboard.Get<FrameGBuffer>() };
		// VisBuffer 経路ではメッシュレット経路のインスタンスを ID ラスタに提出しない(深度 EQUAL が DAG 簡約 / MS 変換式差で
		// 成立しない)ため、payload → pickingId 直引きの入力を渡す。
		const bool fromVisBuffer{ gbuffer.fromVisBuffer };
		const MeshletScene* const meshletScene{ frame.meshletScene };
		pass.AddPasses(frame.graph, frame.state.picking, frame.outputWidth, frame.outputHeight,
			frame.blackboard.Get<FrameDrawLists>().picking, gbuffer.textures.depth, frame.view,
			fromVisBuffer ? gbuffer.visBufferTexture : RGTextureHandle{},
			fromVisBuffer ? frame.blackboard.Get<FrameMeshletCull>().cull.visibleList : RGBufferHandle{},
			fromVisBuffer && meshletScene != nullptr ? meshletScene->InstancesSrv() : 0u,
			/*wireframeLines=*/false,
			fromVisBuffer && meshletScene != nullptr ? meshletScene->MeshesSrv() : 0u);
	}

	void AddDecals(RenderFrame& frame, DecalPass& pass)
	{
		if (frame.scene == nullptr || GCVarDecal.Get() == 0)
		{
			return;
		}
		pass.AddPass(frame.graph, frame.blackboard.Get<FrameGBuffer>().textures, frame.view, frame.scene->GetDecalFeature(),
			frame.scene->GetMaterialSystem().GraphRef(frame.graph), frame.frameIndex);
	}

	namespace
	{
		/** このフレームに velocity の消費者が居るか(無ければパスを積まない = 再ラスタのコストを払わない)。 */
		[[nodiscard]] bool IsVelocityWanted(const RenderFrame& frame)
		{
			const RenderView& view{ frame.view };
			const RenderViewSettings& settings{ view.GetSettings() };
			// Velocity デバッグビューは TAA を切っていても velocity を見たい(モーションブラー/TAA の
			// 入力そのものを確認する枡なので、ここだけは表示モードが生成を要求する)。
			if (settings.viewMode == ViewMode::Velocity)
			{
				return true;
			}
			// TAA / 外部アップスケーラ(履歴の再投影)。
			if (IsTemporalVelocityWanted(EffectiveAaMode(view)))
			{
				return true;
			}
			// 水面 forward は RT1 として velocity を書き足す(PSO の RT1 契約のため TAA が無効でも作る)。
			if (!frame.blackboard.Get<FrameDrawLists>().water.empty())
			{
				return true;
			}
			// モーションブラー(TAA Off / FXAA でも速度が要る)。正射影ではポストが積まないので要らない。
			const bool orthographic{ IsOrthographicView(view) };
			if (!orthographic && settings.IsShown(ShowFlags::MotionBlur) && PostProcessOf(view).Get<MotionBlurParams>().IsActive())
			{
				return true;
			}
			// SSR / RT 反射のテンポラル蓄積(反射面の再投影と交点の前フレーム色)。動体の反射面・映り込みがカメラ再投影だけだと
			// 履歴が隣の物の色を拾ってゴーストになる。
			if (!orthographic && frame.scene != nullptr && settings.IsShown(ShowFlags::Ssr)
				&& (GCVarSsr.Get() != 0 || GCVarReflectionsMode.Get() != 0))
			{
				return true;
			}
			return false;
		}
	}

	void AddVelocity(RenderFrame& frame, VelocityPass& pass, const bool pathTracerWouldOverride)
	{
		FrameVelocity& velocity{ frame.blackboard.Create<FrameVelocity>() }; // 積まないフレームは無効のまま(後段が作り直す)
		// パストレーサがこのフレームを置き換えるなら velocity の消費者は居ない(FrameSceneColor::pathTraced は後段が立てるので、
		// ここは見込みで判定する。RT シーン未準備で PT が走らなかったフレームは TAA / ポストの作り直し経路が補う)。
		if (pathTracerWouldOverride || !IsVelocityWanted(frame))
		{
			return;
		}
		const MeshletVelocityDraw& meshletDraw{ frame.blackboard.Get<FrameMeshletCull>().velocityDraw };
		velocity.texture = pass.AddPass(frame.graph, frame.blackboard.Get<FrameGBuffer>().textures.depth,
			frame.blackboard.Get<FrameDrawLists>().velocity, frame.view,
			meshletDraw.capacity > 0 ? &meshletDraw : nullptr);
	}

	RGTextureHandle AddSsao(RenderFrame& frame, SSAOPass& gtaoPass, CircularOccluderAoPass& occluderPass)
	{
		RenderView& view{ frame.view };
		// r.SSAO.Quality 0 で完全 Off = パス群を積まず無効ハンドルを返す。ライティングは無効を「遮蔽なし(AO=1.0)」として
		// 扱うので追加分岐なしで正しく描ける。
		// 正射影ビュー(エディタの軸固定ペイン)は透視前提の再構成(tanHalfFov / near÷depth)が成り立たないので積まない。
		const int32_t ssaoQuality{ GCVarSsaoQuality.Get() };
		if (ssaoQuality <= 0 || !view.GetSettings().IsShown(ShowFlags::Ssao) || IsOrthographicView(view))
		{
			return {};
		}
		const int32_t qualityLevel{ std::clamp(ssaoQuality - 1, 0, 3) };
		// テンポラル蓄積(TAA / 外部アップスケーラ)が走るフレームはノイズ位相を回して、フレーム間で異なるサンプルを取らせる。
		const uint32_t temporalNoiseIndex{ TemporalNoiseIndex(view) };
		// r.SSAO.Async: 3 パス(prefilter/main/denoise)を compute キューへ。入力は深度/法線の SRV だけ(ラスタ専用状態からの
		// 遷移は RenderGraph が直前のグラフィックスバッチ末尾へ移す)。消費者(ライティング)の手前で自動 SyncPoint。
		const RenderGraph::AsyncComputeScope asyncScope{ frame.graph, GCVarSsaoAsync.Get() != 0 };
		const FrameGBuffer& gbuffer{ frame.blackboard.Get<FrameGBuffer>() };
		// r.SSAO.Method: 手法ごとのパス群を積む。出力(R8_Uint の AO term)の契約は同じ。
		if (GCVarSsaoMethod.Get() == 1)
		{
			CircularOccluderAoSettings settings{};
			settings.qualityLevel = qualityLevel;
			settings.temporalNoiseIndex = temporalNoiseIndex;
			return occluderPass.AddPasses(frame.graph, view, gbuffer.textures.depth, gbuffer.textures.normal, settings);
		}
		SsaoSettings settings{};
		settings.qualityLevel = qualityLevel;
		settings.temporalNoiseIndex = temporalNoiseIndex;
		return gtaoPass.AddPasses(frame.graph, view, gbuffer.textures.depth, gbuffer.textures.normal, settings);
	}
}
