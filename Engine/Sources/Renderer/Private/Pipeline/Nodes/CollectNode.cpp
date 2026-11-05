#include "CollectNode.h"
#include <ZnRenderer/MeshStreamer.h>
#include <ZnCore/Console/Console.h>
#include <cmath>
#include "../PipelineCommon.h"
#include "../InternalProducts.h"
#include "CollectNode.h"
#include "GBufferNode.h"
#include "ShadowNode.h"
#include "SkyNode.h"

#include "../../VisBuffer/MeshletScene.h"
#include "../../VisBuffer/VisBufferResolvePass.h" // VisBufferResolveAsyncEnabled
#include <ZnRenderer/FoliageFeature.h> // kFoliageImpostorViewsPerAxis
#include <ZnRenderer/MaterialCollectionBuffer.h> // Material Parameter Collection の値バッファ Flush
#include <ZnRenderer/SubsurfaceProfileBuffer.h>  // 肌のプロファイルの表の Flush
#include "../../Lighting/SubsurfaceScatteringPass.h" // 既定のプロファイル(r.SSS.*)
#include "../../VisBuffer/MeshletCullPass.h"
#include "../../Shadow/MeshletShadowPass.h"

#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/ViewportHistory.h> // 植生の風の前時刻(ビューごと)
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/SkyAtmosphereFeature.h>
#include <ZnRenderer/SkyLightFeature.h>
#include <ZnRenderer/ReflectionProbeFeature.h>
#include <ZnRenderer/RayTracingScene.h>
#include <ZnRenderer/GpuSkyAtmosphere.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderer/RendererDrawListTags.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnRenderCore/DrawList.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRenderCore/IRenderFeature.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderPhaseStats.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Vector3.h>
#include <algorithm>
#include <cstdint>
#include <cstring>

namespace zen
{

	namespace
	{
		// 植生の風(Foliage.md M4)。v1 はグローバル定数(CVar)。Engine 側の風コンポーネント/局所力は後続。
		static CVarFloat GCVarFoliageWindStrength(
			u8"r.Foliage.Wind.Strength", 1.0f, u8"植生の風の強さ(振幅スケール。0 = 無風)");
		static CVarFloat GCVarFoliageWindSpeed(
			u8"r.Foliage.Wind.Speed", 1.0f, u8"植生の風の速さ(揺れの周波数スケール)");
		static CVarFloat GCVarFoliageWindDirection(
			u8"r.Foliage.Wind.Direction", 0.0f, u8"植生の風向(度。0 = +X、90 = +Z)");
		static CVarFloat GCVarFoliageWindGust(
			u8"r.Foliage.Wind.Gust", 0.5f, u8"植生の風のガスト(脈動の深さ 0..1)");
	}
	void CollectNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		builder.Phase(RenderPhase::BeforeRendering, 0).Branches(RenderBranchMask::All)
			.Produces<DrawListsProduct>().Produces<SunTransmittanceProduct>(RenderProductPhase::ViewPrepare).Produces<MeshletShadowContextProduct>();
	}

	CollectNode::CollectNode(const RenderPipelineBuildContext& context)
		: _device{ context.device }
	{

	}

	CollectNode::~CollectNode()
	{

	}

	void CollectNode::PrepareScene(RenderScenePrepareContext& ctx)
	{
		// scene につきエンジンフレーム 1 回(複数 view が同じ scene を描いても最初だけ。core が絞る)。view は無い。
		ZEN_RENDER_PHASE_ZONE(RenderPhaseZone::CollectPrepareScene, "CollectNode::PrepareScene");
		// マテリアルパラメータバッファ(DEFAULT ヒープ常駐)の追記分コピーを最初に積む
		// (以降の G-Buffer/リゾルブ/PT が record 時に SRV を pull して読む)。追記ゼロなら no-op。
		ctx.scene.GetMaterialSystem().Flush(ctx.graph);
		// Material Parameter Collection の値(実行時に書き換わる)も同じ位置で dirty 範囲をコピーする。
		ctx.scene.GetMaterialCollectionBuffer().Flush(ctx.graph);
		// 肌のプロファイルの表: 枠 0 = 既定のプロファイル(r.SSS.* の今の値)を置いてから、変わっていれば GPU へ転送する
		// (値が同じなら印は立たない = CVar を触らないフレームは転送しない)。
		SubsurfaceProfileBuffer& subsurfaceProfiles{ ctx.scene.GetSubsurfaceProfiles() };
		subsurfaceProfiles.Table().SetDefault(SubsurfaceScatteringPass::CurrentProfileGpu());
		subsurfaceProfiles.Flush(ctx.graph, SubsurfaceScatteringPass::CurrentMaxRadiusU());
		// コンピュートスキニング(全読みパスより前)。「同一 frameIndex の再呼び出しは no-op」契約には device のフレーム番号を渡す
		// (viewport ローカルの FrameIndex だと 2 つ目の viewport が別フレームに見えて二重 dispatch / 取りこぼしになる)。
		ctx.scene.GetSkinningFeature().AddPasses(ctx.graph, ctx.frameIndex);
	}

	void CollectNode::PrepareView(RenderFrame& ctx)
	{
		SunTransmittanceProduct::Type sunTransmittance{};
		const RenderScene* const scene{ ctx.scene };
		RenderView& view{ ctx.view };
		if (ctx.scene == nullptr)
		{
			ctx.Write<SunTransmittanceProduct>(sunTransmittance);
			return;
		}
		// 地形: quadtree LOD cut の更新(**カメラ依存**なので view ごと。MeshFeature へ acquire/release/差し替えを
		// 積む=必ず meshletScene->Update より前)→ dirty ノードの頂点生成 CS(2 つ目以降の view は差分ゼロなら no-op)。
		scene->GetTerrainFeature().UpdateLod(CameraPositionFromWorldToView(view.WorldToView()), ctx.frameIndex);
		// 編集セッション(ブラシ → 合成 → WorldData → 祖先間引き → ノード dirty)は頂点生成より前。dirty 無しなら no-op。
		// 専用グラフで即提出する: ノードテクスチャ(高さ/Slope/Curvature)は UAV で書かれ、SRV へ戻るのはグラフ終端なので、
		// view グラフに積むと同じグラフの頂点生成/リゾルブ/散布が raw index で UAV 状態のテクスチャを読んでしまう。
		scene->GetTerrainEditSession().ExecutePending();
		// 侵食ベイク(進行中のみ。数フレームに分けて液滴 → 熱 → 差分化。完了後は EditorRuntime が読み戻す)。
		// ビューごとに呼ばれるので frameIndex でフレーム 1 回に絞る(液滴バッチがビューポート数ぶん走らないように)。
		scene->GetTerrainErosionBake().AddPasses(ctx.graph, ctx.frameIndex);
		scene->GetTerrainFeature().AddPasses(ctx.graph, ctx.frameIndex);
		// 太陽の大気透過率(CPU 積分)。海洋 forward と不透明ライティングの太陽項に掛ける = スカイと同じ大気で
		// 夕日の太陽が赤く暗くなる。スカイ大気なし/HDR キューブ環境は 1(従来どおり)。
		sunTransmittance.camera = Vector3f{ 1.0f, 1.0f, 1.0f };
		sunTransmittance.sea = Vector3f{ 1.0f, 1.0f, 1.0f };
		if (scene->GetSkyAtmosphereFeature().IsActive() && !scene->GetSkyLightFeature().HasCubeSource())
		{
			const SkyAtmosphereParams& skyParams{ scene->GetSkyAtmosphereFeature().Parameters() };
			Vector3f sunDirection{ skyParams.sunDirection[0], skyParams.sunDirection[1], skyParams.sunDirection[2] };
			GpuDirectionalLight sunLight{};
			if (skyParams.useDirectionalLightAsSun && scene->GetDirectionalLightFeature().TryGetFirstLight(sunLight))
			{
				sunDirection = Vector3f{ -sunLight.direction[0], -sunLight.direction[1], -sunLight.direction[2] };
			}
			const float altitudeKm{ CameraPositionFromWorldToView(view.WorldToView()).GetY() * skyParams.kilometersPerWorldUnit };
			sunTransmittance.camera = SkyAtmosphereFeature::ComputeSunTransmittance(skyParams, sunDirection, altitudeKm);
			// 海は受光点 = 海面高度で引く(高高度カメラの値を海に使うと僅かに明るい)。
			const float seaAltitudeKm{ (std::max)(scene->GetOceanFeature().SeaLevel(), 0.0f) * skyParams.kilometersPerWorldUnit };
			sunTransmittance.sea = SkyAtmosphereFeature::ComputeSunTransmittance(skyParams, sunDirection, seaAltitudeKm);
		}
		ctx.Write<SunTransmittanceProduct>(sunTransmittance);
	}

	void CollectNode::BuildGraph(RenderFrame& ctx)
	{
		DrawListsProduct::Type drawLists{};
		MeshletShadowContextProduct::Type meshletShadowProduct{};

		// 能力で引く(Picking は Recipe で外れたり差し替わったりする。null = その機能なし)。
		IPickingServices* const picking{ ctx.pipeline.Capability<IPickingServices>() };
		// 選択アウトライン(EditorHud)/開発アイコン(SceneOverlay)の有無は Desc が真実(両ノードの生成条件もこれ)。
		const bool hasSelectionOutline{ ctx.pipeline.Settings().editorOverlays };
		const bool hasEditorIcons{ ctx.pipeline.Settings().editorOverlays };
		// 標準ノード同士の内部結合(差し替え対象にしない前提。null 可)。
		MeshletCullPass* const meshletCullPass{ ctx.pipeline.FindNode<GBufferNode>() != nullptr ? &ctx.pipeline.FindNode<GBufferNode>()->MeshletCull() : nullptr };
		MeshletShadowPass* const meshletShadowPass{ ctx.pipeline.FindNode<ShadowNode>() != nullptr ? &ctx.pipeline.FindNode<ShadowNode>()->MeshletShadow() : nullptr };

		RenderGraph& graph{ ctx.graph };
		const RenderScene* const scene{ ctx.scene };
		RenderView& view{ ctx.view };
		MeshletScene* const meshletScene{ ctx.meshletScene };

		// ---- ワイヤフレーム表示(view の ViewMode): 専用リストだけ収集して置き換え描画する
		//      (Render() が collect 直後に早期 return = 以降のパイプラインは一切積まれない)。 ----
		const bool wireframeMode{ view.Settings().viewMode == ViewMode::Wireframe };

		// ---- VisBuffer(メッシュレット GPU 駆動)経路の有効判定。有効な view ではメッシュレット対応
		//      インスタンスが GBuffer リストから抜ける(GPU 駆動側が描く)ため、collect 前に確定させる。
		const bool visBufferEnabled{ GCVarVisBuffer.Get() != 0 && scene != nullptr && !wireframeMode };
		view.SetMeshletGBufferSkip(visBufferEnabled);

		// コンピュートスキニング(全読みパスより前)。VisBuffer の有無に依存しない — レガシー経路
		// (GBuffer/シャドウ/ワイヤフレーム)もスキン済み VB(SetSkinnedFrameState の SRV)を読む。
		// フレームで最初のグラフだけが実 dispatch し、後続 view/プローブの graph は完成済み SRV を
		// 読むだけ(SkinningFeature の契約)。
		// メッシュのページストリーミング: 根ブロック・ページ・常駐表のコピーと公開(Docs/Design/MeshStreaming.md §6.2)。
		// レガシー描画(代用形状 = VisBuffer 無効・ワイヤフレーム・半透明)も根ブロックを読むので、VisBuffer の有無に関係なく
		// 全読みパスより前に積む(グラフごとに 1 回)。
		if (meshletScene != nullptr)
		{
			if (MeshStreamer* const meshStreamer{ meshletScene->Streamer() })
			{
				meshStreamer->AddUploadPasses(graph);
			}
		}
		// メッシュレット GPU シーンは collect/シャドウより先に更新する(シャドウの meshlet カリングが
		// InstancesSrv 等を record 時に読むため)。visBufferEnabled のフレームだけ(それ以外はレガシー全描き)。
		if (visBufferEnabled)
		{
			// 植生の風(全メッシュレット消費者が同じレコードを読む。Update/Flush より前)。
			{
				FoliageWindParams wind{};
				const float radians{ GCVarFoliageWindDirection.Get() * 0.017453292f };
				wind.direction[0] = std::cos(radians);
				wind.direction[1] = 0.0f;
				wind.direction[2] = std::sin(radians);
				wind.speed = GCVarFoliageWindSpeed.Get();
				wind.time = view.TimeSeconds();
				// 前時刻 = このビューの履歴画像を描いたときの時刻(Docs/Design/GameTime.md §4.2)。履歴が無効
				// (初回・シーン差し替え・リサイズ・カメラカット)なら今の時刻 = 動き 0。止まった直後の最初の描画では
				// 前回描いた時刻から止まった時刻までの動きが正しく出る(差を強制的に 0 にしない)。
				ViewportHistory::FoliageWindHistory& windHistory{ ctx.state.foliageWind };
				wind.prevTime = (windHistory.valid && windHistory.epoch == view.TemporalEpoch())
					? windHistory.time : wind.time;
				windHistory = ViewportHistory::FoliageWindHistory{
					.time = wind.time, .epoch = view.TemporalEpoch(), .valid = true };
				wind.gust = GCVarFoliageWindGust.Get();
				wind.strength = GCVarFoliageWindStrength.Get();
				meshletScene->SetFoliageWind(wind);
			}
			// 八面体インポスタのビルボード基準(メインカメラ。Foliage.md M6)。
			meshletScene->SetImpostorView(CameraPositionFromWorldToView(view.WorldToView()), kFoliageImpostorViewsPerAxis);
			meshletScene->Update(scene->GetMeshFeature());
			// 永続 GPU シーンの差分コピーを最初に積む(以降のカリング/ラスタ/リゾルブが VRAM 常駐の
			// 最新レコードを読む)。差分ゼロならパスは積まれない(2 ビュー目以降は自然に no-op)。
			meshletScene->FlushUploads(graph);
			// 植生散布(GPU 生成): 予約範囲へ 128B レコードを直接書く。Flush の後・カリングの前(graph が順序を張る)。
			scene->GetFoliageFeature().AddGeneratePasses(graph, *meshletScene,
				CameraPositionFromWorldToView(view.WorldToView()));
		}
		// メッシュレットシャドウ(r.Shadow.Meshlet): 対応インスタンスの影は GPU 駆動(ライト空間カリング +
		// MS 深度ラスタ)が描く。有効時は MeshFeature の ShadowDepth 提出を同一判定でスキップさせる
		// (collect 前に確定が必要)。出典: REAC 2025 Capcom p51-66(シャドウのメッシュレット化)。
		const bool meshletShadowEnabled{ visBufferEnabled && GCVarShadowMeshlet.Get() != 0
			&& meshletScene->InstanceCount() > 0 && meshletScene->VisibleMeshletCapacity() > 0 };
		view.SetMeshletShadowSkip(meshletShadowEnabled);
		MeshletShadowContext& meshletShadowContext{ meshletShadowProduct.context };
		if (meshletShadowEnabled)
		{
			meshletShadowContext.cullPass = meshletCullPass;
			meshletShadowContext.shadowPass = meshletShadowPass;
			meshletShadowPass->SetSwWavePack(GCVarShadowMeshletSwRasterWavePack.Get() != 0); // Docs/Design/RenderPipeline.md §2-1-l
			meshletShadowPass->SetSwScanline(GCVarShadowMeshletSwRasterScanline.Get() != 0);
			meshletShadowContext.scene = meshletScene;
			meshletShadowContext.lodPixelThreshold = GCVarShadowMeshletLodError.Get();
			meshletShadowContext.maskedLodPixelThreshold = GCVarShadowMeshletLodErrorMasked.Get();
			meshletShadowContext.clusterLodEnabled = GCVarVisBufferClusterLod.Get() != 0;
			meshletShadowContext.occlusionEnabled = GCVarShadowMeshletOcclusion.Get() == 1;
			// 反射プローブのキャプチャは主ビューのカスケード影を借りる(EnvironmentNode)。キャプチャの視点は主ビューに隠れた面も
			// 見るので、キャプチャを始めるフレームは受光面カリングを止める(0 と同じ影を焼く。ShadowReceiverReprojectionGpuFit.md §7)。
			const bool probeCaptureThisFrame{ scene->GetReflectionProbeFeature().WillBeginCapture(ctx.frameIndex) };
			meshletShadowContext.occlusionReproject = GCVarShadowMeshletOcclusion.Get() == 2 && !probeCaptureThisFrame;
			meshletShadowContext.receiverReachTexels =
				static_cast<uint32_t>((std::max)(0, GCVarShadowMeshletOcclusionReceiverReach.Get()));
			// VisBuffer リゾルブを async にしたときはシャドウのカリングをグラフィックスへ戻す(compute キューは宣言順に
			// 直列 = リゾルブの後ろに並んだカリングをシャドウのラスタが待ち、重なりが消える)。
			meshletShadowContext.asyncCompute = GCVarShadowMeshletAsync.Get() != 0 && !VisBufferResolveAsyncEnabled();
			meshletShadowContext.occlusionMinHzbTexels =
				static_cast<uint32_t>((std::max)(1, GCVarShadowMeshletOcclusionMinTexels.Get()));
			// Masked の影のマスク評価(Docs/Design/MeshletShadowMasked.md)。共有バッファの SRV はフレームごとに引く
			// (再生成で index が変わりうる = DrawPacket と同じ規約)。時刻はメインビューのマスクと同じ。
			meshletShadowContext.material.materialBufferSrv = scene->GetMaterialSystem().BufferSrvIndex();
			meshletShadowContext.material.timeSeconds = view.TimeSeconds();
			meshletShadowContext.unorderedSlots = GCVarShadowMeshletUnorderedSlots.Get() != 0;
			meshletShadowContext.hierarchyCull = static_cast<uint32_t>((std::clamp)(GCVarMeshletHierarchyCull.Get(), 0, 2));
			meshletShadowContext.hierarchyNodeOcclusion = GCVarShadowMeshletHierarchyOcclusion.Get() != 0 ? 1u : 0u;
			meshletShadowContext.receiverSliceMode = static_cast<uint32_t>(std::clamp<int32_t>(GCVarShadowMeshletOcclusionReceiverSlices.Get(), 0, 2));
			meshletShadowContext.swRaster = GCVarShadowMeshletSwRaster.Get() != 0;
			meshletShadowContext.swPixelThreshold = GCVarShadowMeshletSwPixelThreshold.Get();
			meshletShadowContext.minContributionTexels = GCVarShadowMeshletMinContribution.Get();
			meshletShadowContext.stats = ctx.pipeline.FindNode<GBufferNode>() != nullptr ? &ctx.pipeline.FindNode<GBufferNode>()->Stats() : nullptr;
			meshletShadowProduct.valid = true;
		}

		// ---- draw list mask: このフレームで必要なリストだけ収集させる(feature は 1 回走査)。 ----
		DrawListMask drawListMask{};
		if (wireframeMode)
		{
			// ワイヤフレームは専用リスト+選択マスクのみ(GBuffer/シャドウ等は収集しない=コストゼロ)。
			// 選択アウトラインは置き換え表示にも乗せる(EditorHud は全分岐)。ゲートは通常経路と同一。
			drawListMask.Set(DrawListTags::Wireframe);
			if (hasSelectionOutline && scene != nullptr && GCVarSelectionOutline.Get() != 0
				&& (scene->GetMeshFeature().HasSelection() || scene->GetEditorIconFeature().HasSelection()))
			{
				drawListMask.Set(DrawListTags::SelectionMask);
			}
			// クリック選択も通常どおり効かせる(ワイヤ表示は ID ラインラスタ=線そのものに当てる)。
			if (picking != nullptr && picking->HasPendingPick())
			{
				drawListMask.Set(DrawListTags::Picking);
			}
			view.SetDrawListMask(drawListMask);
			if (scene != nullptr)
			{
				for (IRenderFeature* feature : scene->Features())
				{
					feature->CollectDrawPackets(view);
				}
			}
			const auto copyWireList = [&graph, &view](DrawListTag tag) -> Span<const DrawPacket>
			{
				const Span<const DrawPacket> src{ view.GetDrawList(tag) };
				const Span<DrawPacket> dst{ graph.AllocateFrameArray<DrawPacket>(src.size()) };
				if (!src.empty())
				{
					std::memcpy(dst.data(), src.data(), src.size() * sizeof(DrawPacket));
				}
				return Span<const DrawPacket>{ dst.data(), dst.size() };
			};
			// 透視型(深度テストなし)は描画順=重なり順。選択(sortKey=1)を後段へ=オレンジ線を最前面に。
			view.SortDrawList(DrawListTags::Wireframe);
			drawLists.wireframe = copyWireList(DrawListTags::Wireframe);
			drawLists.selection = copyWireList(DrawListTags::SelectionMask);
			drawLists.picking = copyWireList(DrawListTags::Picking);
			drawLists.visBufferEnabled = false;
			ctx.Write<DrawListsProduct>(drawLists);
			ctx.Write<MeshletShadowContextProduct>(meshletShadowProduct);
			return;
		}
		drawListMask.Set(DrawListTags::GBuffer);
		drawListMask.Set(DrawListTags::Translucent); // 半透明が無ければ空リスト = コストなし
		drawListMask.Set(DrawListTags::TranslucentAfterDof); // DOF 後に合成する半透明(TranslucencyPass.md §10。無ければ空リスト)
		drawListMask.Set(DrawListTags::Water);       // 水面(海が無ければ空リスト)
		if (scene != nullptr && GCVarShadow.Get() != 0)
		{
			// 影の受光面の印(深度に無い受光面 = 半透明・水面。r.Shadow.Meshlet.Occlusion 2 のときだけ。
			// Docs/Design/ShadowReceiverReprojectionGpuFit.md §7)。半透明・水が無ければ空リスト。
			if (meshletShadowEnabled && meshletShadowContext.occlusionReproject
				&& GCVarShadowMeshletOcclusionForwardReceivers.Get() != 0)
			{
				drawListMask.Set(DrawListTags::ShadowReceiver);
			}
			drawListMask.Set(DrawListTags::ShadowDepth);
			// Masked マテリアル用のポイントライト距離マップ提出(Masked が無ければ空リスト=コストなし)。
			drawListMask.Set(DrawListTags::ShadowDistance);
		}
		if (IsTemporalVelocityWanted(EffectiveAaMode(ctx.view)))
		{
			drawListMask.Set(DrawListTags::Velocity); // TAA / 外部アップスケーラ用。パストレーサ有効時は未消費(収集コストのみ)
		}
		if (picking != nullptr && picking->HasPendingPick())
		{
			drawListMask.Set(DrawListTags::Picking);
		}
		if (hasSelectionOutline && scene != nullptr && GCVarSelectionOutline.Get() != 0
			&& (scene->GetMeshFeature().HasSelection() || scene->GetEditorIconFeature().HasSelection()))
		{
			drawListMask.Set(DrawListTags::SelectionMask);
		}
		// エディタ開発アイコン(表示の真実は per-view の showEditorIcons。feature 側も同設定でゲートする
		// = OFF の view ではアイコンが Picking/SelectionMask にも載らない)。
		if (hasEditorIcons && scene != nullptr && view.Settings().showEditorIcons)
		{
			drawListMask.Set(DrawListTags::EditorIcon);
		}
		view.SetDrawListMask(drawListMask);

		// 各 feature が view のタグ別 draw list へ DrawPacket を提出(O3DE RPI 流の collect。GPU upload は伴わない)。
		if (scene != nullptr)
		{
			for (IRenderFeature* feature : scene->Features())
			{
				feature->CollectDrawPackets(view);
			}
		}
		view.SortDrawList(DrawListTags::GBuffer); // 深度/ID 系リストは順序不問(ソート不要)
		view.SortDrawList(DrawListTags::EditorIcon); // 奥→手前(sortKey = 反転 view 深度。アルファ合成順)
		view.SortDrawList(DrawListTags::Translucent); // 遠→手前+安定 ID(MakeTranslucentSortKey)
		view.SortDrawList(DrawListTags::TranslucentAfterDof); // 同じ sortKey(層の中で遠→手前)

		// 各リストを graph 所有のフレームメモリへコピー(外部寿命に依存しない=暗黙 lifetime を排除)。
		const auto copyList = [&graph, &view](DrawListTag tag) -> Span<const DrawPacket>
		{
			const Span<const DrawPacket> src{ view.GetDrawList(tag) };
			const Span<DrawPacket> dst{ graph.AllocateFrameArray<DrawPacket>(src.size()) };
			if (!src.empty())
			{
				std::memcpy(dst.data(), src.data(), src.size() * sizeof(DrawPacket));
			}
			return Span<const DrawPacket>{ dst.data(), dst.size() };
		};
		drawLists.gbuffer = copyList(DrawListTags::GBuffer);
		drawLists.shadow = copyList(DrawListTags::ShadowDepth);
		drawLists.shadowDistance = copyList(DrawListTags::ShadowDistance);
		drawLists.velocity = copyList(DrawListTags::Velocity);
		drawLists.picking = copyList(DrawListTags::Picking);
		drawLists.selection = copyList(DrawListTags::SelectionMask);
		drawLists.editorIcon = copyList(DrawListTags::EditorIcon);
		drawLists.translucent = copyList(DrawListTags::Translucent);
		drawLists.translucentAfterDof = copyList(DrawListTags::TranslucentAfterDof);
		drawLists.water = copyList(DrawListTags::Water);
		drawLists.shadowReceiver = copyList(DrawListTags::ShadowReceiver);

		// 成果(以降のノードが読む)。
		drawLists.visBufferEnabled = visBufferEnabled;
		ctx.Write<DrawListsProduct>(drawLists);
		ctx.Write<MeshletShadowContextProduct>(meshletShadowProduct);
	}

}
