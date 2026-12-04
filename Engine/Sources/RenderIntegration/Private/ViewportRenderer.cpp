#include <ZnRenderCore/PassConstantsCapture.h>
#include <ZnRenderer/PostProcess/PostProcessResolve.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderIntegration/ViewportRenderer.h>
#include <ZnRenderIntegration/FramePacket.h>
#include <ZnEngine/CameraState.h>
#include <ZnEngine/RenderViewBuilder.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/TemporalJitter.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnCore/Logging/Log.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/ViewState.h>
#include <ZnRenderer/PostProcess/ExposureParams.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Console/Console.h>
#include <algorithm>
#include <cmath>
// PerView.slang の PerView(b1)の生成ミラー(gViewParamsCB)。PerView を import する任意のエントリの .g.h に含まれる。
#include <Passes/DeferredLighting.PsDeferredLighting.g.h>
#include <cstring>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogViewportRenderer, Info, All);

	namespace
	{
		// 手書きミラーは廃止。レイアウトは .g.h の static_assert が保証する。
		using PerViewConstants = generated::targets::windows_dx12::gViewParamsCB;

		// 内部解像度 / 出力解像度(通常描画の分岐のみ。置き換え表示(ワイヤ/バッファ可視化)は等倍)。
		// 外部アップスケーラ(FSR/XeSS 等)が無い構成では AddUpscale がバイリニアでフォールバックする。
		// 外部アップスケーラが品質段階から内部解像度を決めるときは、その希望(ITemporalUpscaler::ResolveTemporalSetup)が優先される。
		CVarFloat GCVarRenderScale(u8"r.RenderScale", 1.0f, u8"内部解像度の比(0.25..1。1 = 等倍)。Main 分岐のみ。アップスケーラが希望を持てばそちらが優先");

		[[nodiscard]] uint32_t ScaledExtent(const uint32_t extent, const float scale) noexcept
		{
			return (std::max)(1u, static_cast<uint32_t>(std::lround(static_cast<float>(extent) * scale)));
		}

	}

	// 結線層の責務は **view の準備だけ**: view の入力(camera/size。フレームパケット)から RenderView を組み、
	// per-view 定数を upload する。パス構成(G-Buffer → ライティング)の実行は Renderer の RenderPipeline。
	RGTextureHandle RenderViewport(RenderGraph& graph, RenderSystem& system, const FramePacketSet& packets, const ViewFramePacket& input)
	{
		return RenderViewport(graph, system, packets, input, DisplayOutput{}).color;
	}

	ViewportRenderOutput RenderViewport(RenderGraph& graph, RenderSystem& system, const FramePacketSet& packets,
		const ViewFramePacket& input, const DisplayOutput& display)
	{
		rhi::Device& device{ system.GetDevice() };

		// 視点・設定・時刻・scene・寸法は**フレームパケットの値**だけを読む(同期点で確定し、描画発行の直前に写したもの)。
		// ゲーム側の ViewportContext / CameraState は読まない。
		const CameraState* const inputCamera{ input.hasCamera ? &input.camera : nullptr };
		const uint64_t viewId{ static_cast<uint64_t>(input.viewport) };

		// scene は描画側の所有物。パケットの公開後に破棄されていないか(世代も)確かめてから使う。
		RenderScene* scene{ input.scene };
		if (scene != nullptr && !system.IsLiveScene(scene, input.sceneEpoch))
		{
			ZEN_LOG(LogViewportRenderer, Warning,
				u8"[RenderViewport] view の入力が指す scene は破棄済みです(viewport {Viewport})。空シーンとして描きます", viewId);
			scene = nullptr;
		}

		const uint32_t width{ input.outputWidth };
		const uint32_t height{ input.outputHeight };

		// viewport 専属のパイプライン(パス構成)と view 状態(テンポラル履歴・露出適応の所有者)。
		// 状態は ViewportId 対応で pipeline と別管理=パイプライン再生成でも履歴を失わない。
		// PSO は PsoCache 共有なので初回生成も薄い。閉鎖時は DestroyViewportPipeline/DestroyViewState。
		RenderPipeline& pipeline{ system.GetOrCreateViewportPipeline(viewId) };
		ViewState& viewState{ system.GetOrCreateViewState(viewId) };

		// テンポラル設定(内部解像度比 + ジッタ)はパイプライン(標準 TAA か外部アップスケーラ)が決める。
		// 置き換え表示の分岐とパストレーサは等倍・ジッタ無し(ResolveTemporalViewSetup が返す)。
		TemporalViewSetupRequest temporalRequest{};
		temporalRequest.frameIndex = input.frameCount;
		temporalRequest.outputWidth = width;
		temporalRequest.outputHeight = height;
		// ビデオメモリ予算超過時は RenderSystem が上限を下げる(r.RenderScale.VramLimit)。アップスケーラが
		// 品質段階から自前の比を返す構成ではそちらが優先される(既に内部解像度が低い)。
		temporalRequest.requestedRenderScale = std::clamp(
			(std::min)(GCVarRenderScale.Get(), system.VideoMemoryRenderScaleLimitValue()), 0.25f, 1.0f);
		const TemporalViewSetup temporal{ pipeline.ResolveTemporalViewSetup(input.settings, temporalRequest) };

		// 内部(レンダー)解像度: viewport(出力)サイズ × 比。置き換え表示の分岐は等倍(アップスケーラを通らない)。
		const float renderScale{ std::clamp(temporal.renderScale, 0.25f, 1.0f) };
		const uint32_t renderWidth{ width > 0 ? ScaledExtent(width, renderScale) : 0 };
		const uint32_t renderHeight{ height > 0 ? ScaledExtent(height, renderScale) : 0 };

		// ローカル RenderView を組む(サイズ確定後=初回/リサイズで不正にならない)。
		RenderView view{};
		if (inputCamera != nullptr)
		{
			view = BuildRenderView(*inputCamera, renderWidth, renderHeight);
		}
		else
		{
			view.SetDimensions(renderWidth, renderHeight);
		}
		view.SetOutputDimensions(width, height);

		// ---- テンポラルジッタ注入(系列は provider: TAA = Halton(2,3) 8 位相 / アップスケーラ = 比に応じた長い系列)。 ----
		// prev 行列と velocity は **unjittered** で計算するため、注入前の viewProj を控えてから
		// viewToClip の列 2 x/y を書き換える(ndc.x = ... - m[8] なので +jitter するには減算)。
		const Matrix44f unjitteredViewProj{ view.GetViewProj() };
		const Matrix44f unjitteredInvViewProj{ unjitteredViewProj.InverseFast() };
		float jitterX{ 0.0f };
		float jitterY{ 0.0f };
		if (temporal.active && inputCamera != nullptr && width > 0 && height > 0)
		{
			// ピクセル単位([-0.5, 0.5]・内部解像度)→ NDC 単位(ndc += 2 * pixel / renderSize)。
			jitterX = temporal.pixelX * 2.0f / static_cast<float>(renderWidth);
			jitterY = temporal.pixelY * 2.0f / static_cast<float>(renderHeight);
			Matrix44f jitteredProj{ view.GetViewToClip() };
			float m[16];
			std::memcpy(m, &jitteredProj, sizeof(m));
			if (inputCamera->projection == CameraProjection::Orthographic)
			{
				// 正射影は w'=1 で列 2 は z 係数 — 列 2 に書くと NDC オフセットが深度比例のシアーになる。
				// 平行移動列(列 3)へ加算すれば ndc.xy += jitter(velocity 側の unjitter `-= jitter*w` は
				// w'=1 なので透視と同じ式のまま相殺する)。
				m[12] += jitterX;
				m[13] += jitterY;
			}
			else
			{
				// 透視(無限遠 reverse-Z)は w' = -z_view(列 2 の w 行 = -1)。列 2 x/y の減算で
				// clip.xy += jitter·w' = NDC 定数オフセットになる。
				m[8] -= jitterX;
				m[9] -= jitterY;
			}
			std::memcpy(&jitteredProj, m, sizeof(m));
			view.SetViewTransforms(view.GetWorldToView(), jitteredProj);
			view.SetUnjitteredViewProj(unjitteredViewProj); // テンポラル再投影(TAA/SSR/雲)用
			view.SetJitter(jitterX, jitterY); // GPU カリング側が unjittered を復元するための控え
			view.SetTemporalAccumulationActive(true); // ノイズの時間位相を回すパス(SSAO / 肌 SSS)が読む
		}

		// ポストプロセスの解決(Docs/Design/PostProcessRegistry.md §5〜§6): 登録既定値 → この view の基底(Override 付き)
		// → Scene の Volume 群(カメラ位置で距離 × Weight × Priority)→ カメラ層(この view の出どころ Entity)→ 開発用 CVar。
		// 描画はこの解決結果だけを読む(RenderView が指す。次の同期点まで不変)。ビュー定数(露出)が読むので、その前に解決する。
		{
			// 基底はこのフレームの入力(基底を持つ view には毎フレーム届く。無い = 基底なし)。描画側は持ち越さない。
			const PostProcessFramePacket* const postProcess{ packets.Find<PostProcessFramePacket>(input.viewport) };
			PostProcessResolveInputs resolveInputs{};
			resolveInputs.base = postProcess != nullptr ? &postProcess->base : nullptr;
			resolveInputs.scene = scene != nullptr ? &scene->GetPostProcessVolumeFeature() : nullptr;
			resolveInputs.hasPosition = inputCamera != nullptr;
			if (inputCamera != nullptr)
			{
				resolveInputs.position = inputCamera->position;
				resolveInputs.cameraEntityRaw = inputCamera->sourceEntityRaw;
			}
			ResolvePostProcess(resolveInputs, viewState.postProcess);
			ApplyDevelopmentPostProcessOverrides(viewState.postProcess);
			view.SetPostProcess(&viewState.postProcess);
		}

		// per-view 定数(viewProj + invViewProj + cameraWorldPos + 前フレーム行列)を upload し
		// view へ GpuVirtualAddress を載せる。viewProj/invViewProj はジッタ入り(描画・深度復元と整合)、
		// prev 行列は unjittered(モーション/再投影をジッタで汚さない)。
		PerViewConstants perView{};
		perView.viewProj = view.GetViewProj();
		perView.invViewProj = view.GetViewProj().InverseFast();
		perView.invViewProjUnjittered = unjitteredInvViewProj; // prevViewProj(unjittered)との再投影組

		if (inputCamera != nullptr)
		{
			std::memcpy(&perView.cameraWorldPos, &inputCamera->position, sizeof(perView.cameraWorldPos));
		}

		// 前フレーム行列(テンポラルリプロジェクション用)。初回/カメラカット(valid=false)は現在値で
		// 代用し、再投影を恒等にする=ゴーストを出さない。
		// 行列は描画側の状態(ViewState)。入力の世代が保存時と違えば無効 = カメラカット・リサイズ・シーン差し替え。
		ViewState::ViewMatrixHistory& history{ viewState.viewMatrices };
		const bool historyValid{ history.valid && history.epoch == input.historyEpoch };
		// カメラカット等でテンポラル履歴が切れた = 新しいショットの見え方。見積もり(1 フレーム遅れ・要求は優先度なし)を
		// 待たずに先読みの要求を出す(前のショットの先読みは打ち切る。60 フレームで開くので待ち続けない)。
		if (!historyValid && inputCamera != nullptr && scene != nullptr)
		{
			system.PrefetchAfterCut(viewId, view, scene->GetMeshFeature());
		}
		perView.prevViewProj = historyValid ? history.prevViewProj : unjitteredViewProj;
		perView.prevInvViewProj = historyValid ? history.prevInvViewProj : unjitteredInvViewProj;
		view.SetPrevViewProj(perView.prevViewProj); // GPU オクルージョンも前フレーム Hi-Z を前フレーム行列で引く
		perView.frameIndex = static_cast<uint32_t>(input.frameCount);
		// マテリアルの Exposure ノード(MaterialObjectContext.md O4): 常駐の自動露出の状態(= 前フレームの確定値)。設定は今フレームに
		// 解決したポストプロセス(VisBuffer リゾルブ・Tonemap と同じ)。Manual の view・カメラカット(履歴世代が変わった)は状態を使わない
		// (前の Auto の値・前のショットの値が残っているため)。
		{
			const ExposureParams& exposureSettings{ viewState.postProcess.Get<ExposureParams>() };
			const bool useState{ exposureSettings.mode != ExposureMode::Manual && viewState.AutoExposureStateUsableFor(input.historyEpoch) };
			perView.exposureStateSrvPlusOne = useState ? device.GetSrvIndex(viewState.autoExposure.exposure) + 1u : 0u;
			perView.manualExposure = exposureSettings.ManualExposure();
		}
		const float jitter[2]{ jitterX, jitterY };
		const float prevJitter[2]{ historyValid ? history.prevJitterX : jitterX,
			historyValid ? history.prevJitterY : jitterY };
		std::memcpy(&perView.jitter, jitter, sizeof(jitter));
		std::memcpy(&perView.prevJitter, prevJitter, sizeof(prevJitter));

		const rhi::TransientAllocation viewConstants{ device.AllocateTransient(sizeof(PerViewConstants), 256) };
		std::memcpy(viewConstants.cpuAddress, &perView, sizeof(PerViewConstants));
		PassConstantsCapture::Record(u8"view", &perView, sizeof(PerViewConstants)); // 切り分け用の書き出し(取り込み中だけ)
		view.SetViewConstants(viewConstants.gpuAddress);

		// TAA 後のオーバーレイ(グリッド/ギズモ/アイコン等)用の unjittered 版。ジッタ入りで描くと蓄積を
		// 受けない絵が毎フレーム ±0.5px 揺れる。ジッタ無しフレームは同一内容なので upload しない(= 同 VA)。
		if (jitterX != 0.0f || jitterY != 0.0f)
		{
			PerViewConstants perViewUnjittered{ perView };
			perViewUnjittered.viewProj = unjitteredViewProj;
			perViewUnjittered.invViewProj = unjitteredInvViewProj;
			const float zeroJitter[2]{ 0.0f, 0.0f };
			std::memcpy(&perViewUnjittered.jitter, zeroJitter, sizeof(zeroJitter));
			const rhi::TransientAllocation unjittered{ device.AllocateTransient(sizeof(PerViewConstants), 256) };
			std::memcpy(unjittered.cpuAddress, &perViewUnjittered, sizeof(PerViewConstants));
			view.SetViewConstantsUnjittered(unjittered.gpuAddress);
		}
		else
		{
			view.SetViewConstantsUnjittered(0);
		}

		// 今フレームの行列を保存する(次フレームの prev になる)。**unjittered** を保存すること。
		history.prevViewProj = unjitteredViewProj;
		history.prevInvViewProj = unjitteredInvViewProj;
		history.prevJitterX = jitterX;
		history.prevJitterY = jitterY;
		history.epoch = input.historyEpoch;
		history.valid = true;

		// 視点依存リソース(履歴テクスチャ等)のキーと時刻。Renderer 層を Engine 層(ViewportId)に
		// 依存させないため素の uint64 で運ぶ。
		view.SetViewId(viewId);
		view.SetFrameIndex(input.frameCount);
		view.SetTemporalEpoch(input.historyEpoch); // 履歴テクスチャ/露出が世代差で一括無効化するためのキー
		view.SetTimeSeconds(input.timeSeconds);

		// view 単位の描画設定(ViewMode/露出)。真実は ViewportContext(永続)で、描画が読むのはフレームパケットの
		// コピー。パイプラインは view.GetSettings() を読むだけ。
		view.SetSettings(input.settings);
		// 同じ scene を描く view のどれかがパストレーサを使うか(scene の準備は最初に描いた view から 1 回だけ決まる)。
		if (scene != nullptr)
		{
			bool pathTracerDemand{ false };
			for (const ViewFramePacket& other : packets.All<ViewFramePacket>())
			{
				pathTracerDemand = pathTracerDemand || (other.scene == scene && other.settings.pathTracing);
			}
			view.SetScenePathTracerDemand(pathTracerDemand);
		}
		view.SetDisplayOutput(display); // 表示先(窓の性質。HdrOutput.md §3)
		// デバッグ線とギズモの見た目もフレームパケットの値(描画はシーンのキューやグローバルのギズモを読まない)。
		// デバッグ線はそのシーンのもの(入力の scene の世代で引く。ポインタは読まない)。scene を使わない(無い / 破棄済み)ときは描かない。
		const DebugLinesFramePacket* const debugLines{ scene != nullptr
			? packets.Find<DebugLinesFramePacket>(FrameSceneKey{ input.sceneEpoch }) : nullptr };
		view.SetDebugLines(debugLines != nullptr ? debugLines->lines : Span<const DebugLineSegment>{});
		const GizmoFramePacket* const gizmo{ packets.Find<GizmoFramePacket>() };
		view.SetGizmoDrawState(gizmo != nullptr ? &gizmo->state : nullptr);


		// GPU ピックの要求は view の状態へ置く(このあとの描画で PickingPass が消費する)。ピッキングを持たない
		// パイプライン(ゲーム view)への要求は捨てる(消費者が居ないので残すと溜まる)。
		if (const PickRequestFramePacket* const pick{ packets.Find<PickRequestFramePacket>(input.viewport) };
			pick != nullptr && pipeline.SupportsPicking())
		{
			viewState.picking.hasRequest = true;
			viewState.picking.requestX = pick->x;
			viewState.picking.requestY = pick->y;
		}

		// テクスチャストリーミングの見積もり(このビューの距離と解像度 → マテリアルのテクスチャへ要求)。
		// 決定は次の描画フレームの先頭(RenderSystem::BeginRenderFrame)= 1 フレーム遅れ。
		if (scene != nullptr)
		{
			// 遮蔽(このビューで箱が Hi-Z に隠れていたインスタンス。数フレーム遅れ)も渡す = 視錐台の外と同じく粗く要求する。
			// 展開が止まっていたら使わない(メッシュレットの経路を通らないフレーム = r.VisBuffer 0・ワイヤフレーム・遮蔽の診断表示などでは
			// 展開が呼ばれず、古いビットが残る。古い判定で粗く要求し続けない = 全部見えている扱い)。
			const ViewState::InstanceVisibilityState& visibility{ viewState.instanceVisibility };
			constexpr uint64_t kFreshFrames{ 8 };
			const bool fresh{ visibility.resolvedFrame != 0 && view.GetFrameIndex() <= visibility.resolvedFrame + kFreshFrames };
			const std::vector<uint64_t>& occluded{ visibility.occludedByInstanceIndex };
			system.GetRenderTextureSystem().GetStreamer().AccumulateView(view, scene->GetMeshFeature(),
				fresh ? Span<const uint64_t>{ occluded.data(), occluded.size() } : Span<const uint64_t>{});
			// デカールのマテリアルのテクスチャ(メッシュのインスタンスではないので上の見積もりに載らない)。
			system.GetRenderTextureSystem().GetStreamer().AccumulateDecals(view, scene->GetDecalFeature());
		}

		// 準備済み view + scene をパイプラインへ(collect/G-Buffer/ライティングは Renderer 側)。
		ViewportRenderOutput output{};
		output.color = pipeline.Render(graph, scene, view, viewState, &output.hdrColor);
		return output;
	}
}
