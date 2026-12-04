#include <ZnEntry/EngineLoop.h>
#include "EngineLoopRenderChain.h"
#include "EngineViewPresentation.h"
#include "FramePhaseTimer.h"
#include <ZnCore/Console/Console.h>
#include <ZnEngine/Animation/WorldAnimationAttachment.h>
#include <ZnEngine/IViewportClient.h>
#include <ZnRenderCore/RenderPhaseStats.h>
#include <ZnRenderCore/TransformGizmo.h>
#include <ZnRenderIntegration/FramePacket.h>
#include <ZnRenderIntegration/WorldRenderAttachment.h>
#include <ZnRenderer/RenderMeshSystem.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderSceneWriteGate.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnUi/UiApplication.h>
#include <ZnUi/UiRenderer.h>
#include <cmath>
#include <memory>
#include <vector>

namespace zen
{
	namespace
	{
		// フレーム駆動側が名指しで扱う 2 つの描画添付(編集用 / Play 中のゲーム)。それ以外(プレビュー・サムネイルなど)は「そのほか」。
		struct FrameWorlds final
		{
			WorldRenderAttachment* editorRender{ nullptr };
			WorldRenderAttachment* gameRender{ nullptr };

			[[nodiscard]] bool IsAuxiliary(const WorldRenderAttachment* const attachment) const
			{
				return attachment != editorRender && attachment != gameRender;
			}
		};

		[[nodiscard]] FrameWorlds ResolveFrameWorlds(WorldContext& worldContext)
		{
			World* const gameWorld{ worldContext.Game() };
			return FrameWorlds{
				.editorRender = worldContext.Editor().Subsystems().Get<WorldRenderAttachment>(),
				.gameRender = gameWorld != nullptr ? gameWorld->Subsystems().Get<WorldRenderAttachment>() : nullptr };
		}

		// 変更検出の flush: セッターの MarkChanged / 構造変更が積んだ「変更 Entity リスト」を描画へ反映する(binder が SyncEntity)。
		// 描画添付を持つ World を全部 flush する: editor / game(非アクティブ側の binding も新鮮に保つ = play 終了時の巻き戻りが即時)→
		// そのほか(プレビュー・サムネイル。作った順)。持ち主は自分で flush しない = どの World も、同じ同期点・同じ手順で渡る。
		// 窓の外で起きた破棄の解放もここで行われる。FlushChangedEntities は自分で同期点の窓(RenderSceneWriteGate の SyncWindow)を開く。
		// 積まれたコマンドは適用せずに残し、下でフレームパケットへ載せる。
		void FlushChangedEntities(const FrameWorlds& worlds)
		{
			if (worlds.editorRender != nullptr)
			{
				worlds.editorRender->Binding().FlushChangedEntities(RenderSceneBinder::SyncPointApply::Deferred);
			}
			if (worlds.gameRender != nullptr)
			{
				worlds.gameRender->Binding().FlushChangedEntities(RenderSceneBinder::SyncPointApply::Deferred);
			}
			for (WorldRenderAttachment* const attachment : WorldRenderAttachment::Live())
			{
				if (worlds.IsAuxiliary(attachment))
				{
					attachment->Binding().FlushChangedEntities(RenderSceneBinder::SyncPointApply::Deferred);
				}
			}
		}

		// スキンメッシュの今フレーム状態を確定(ping-pong flip+palette+境界の push+離散 LOD 選択)。
		// アニメ評価(PreRender tick)より後・描画より前に 1 回。
		// LOD 選択の視点はメインビューポートのカメラ(game camera モード込みで context が指す現物)。
		void UpdateSkinnedFrames(const FrameWorlds& worlds, WorldContext& worldContext, ViewportContextRegistry& viewports,
			const ViewportId mainViewportId, const uint64_t renderFrameIndex)
		{
			if (WorldRenderAttachment* render{ worldContext.Active().Subsystems().Get<WorldRenderAttachment>() })
			{
				RenderSceneBinder::SkinnedLodView lodView{};
				if (const ViewportContext* mainContext{ viewports.get(mainViewportId) })
				{
					if (const CameraState* camera{ mainContext->Camera() })
					{
						lodView.position = camera->position;
						lodView.tanHalfFovY = std::tan(camera->fovYRadians * 0.5f);
						lodView.valid = true;
					}
				}
				// 描画シーンへは書かない(Deferred): 求めた入力は下でフレームパケットへ載せ、公開の後に適用する。
				render->Binding().UpdateSkinnedFrames(renderFrameIndex,
					worldContext.Active().Subsystems().Get<WorldAnimationAttachment>(), lodView, RenderSceneBinder::SyncPointApply::Deferred);
			}
			// そのほかの World: 持ち主が頼んだ時だけ(ポーズの供給元と視点は持ち主が決める。WorldRenderAttachment::RequestSkinFrame)。
			for (WorldRenderAttachment* const attachment : WorldRenderAttachment::Live())
			{
				WorldRenderAttachment::SkinFrameRequest request{};
				if (worlds.IsAuxiliary(attachment) && attachment->TakeSkinFrameRequest(request))
				{
					attachment->Binding().UpdateSkinnedFrames(renderFrameIndex, request.animation, request.lodView,
						RenderSceneBinder::SyncPointApply::Deferred);
				}
			}
		}

		// オフスクリーンを合成先の矩形(draw item。PreDraw で発行済み)の寸法に追従させる(**変化時のみ** = リサイズドラッグ中の
		// RT 再確保を毎フレームにしない)。サイズが変わったら視点履歴(TAA 等)は無効化する。
		void ResizeViewportsToDrawItems(ViewportContextRegistry& viewports, const std::vector<ViewportDrawItem>& drawItems)
		{
			for (const ViewportDrawItem& item : drawItems)
			{
				ViewportContext* const context{ viewports.get(item.id) };
				if (context == nullptr || item.width == 0 || item.height == 0)
				{
					continue;
				}
				Viewport& viewport{ context->GetViewport() };
				if (viewport.Width() != item.width || viewport.Height() != item.height)
				{
					viewport.Resize(item.width, item.height);
					context->InvalidateTemporalHistory();
				}
			}
		}

		// 資産の準備と退役・スキニングの入力: 結線層が積んだ分を、描画添付ごとに置く。適用は公開の後(ApplyPublishedFrame)。
		void AddSceneUpdatePackets(FramePacketSet& packets, WorldRenderAttachment* const attachment)
		{
			if (attachment == nullptr)
			{
				return;
			}
			// メッシュの GPU への準備の要求(上の flush で結線層が積んだ分。§7-6)。描画側の待ち行列へ渡すのは公開の後(下)。
			{
				std::vector<RenderMeshSystem::PrepareRequest> requests{};
				std::vector<RenderMeshSystem::SkinnedPrepareRequest> skinnedRequests{};
				const bool hasRequests{ attachment->Binding().Bridge().TakePendingMeshPreparations(requests) };
				const bool hasSkinnedRequests{ attachment->Binding().Bridge().TakePendingSkinnedMeshPreparations(skinnedRequests) };
				if (hasRequests || hasSkinnedRequests)
				{
					FramePacketWriter<MeshPrepareFramePacket> prepare{ packets.Create<MeshPrepareFramePacket>(FrameSceneKey::Of(&attachment->Scene())) };
					prepare->requests = std::move(requests);
					prepare->skinnedRequests = std::move(skinnedRequests);
				}
				// 消えた世代の GPU 実体の退役(同じく flush で積まれた分)。適用は、全 scene の更新の後(下)。
				std::vector<RenderAssetKey> retires{};
				std::vector<RenderAssetKey> skinnedRetires{};
				if (attachment->Binding().Bridge().TakePendingMeshRetires(retires, skinnedRetires))
				{
					FramePacketWriter<MeshRetireFramePacket> retire{ packets.Create<MeshRetireFramePacket>(FrameSceneKey::Of(&attachment->Scene())) };
					retire->keys = std::move(retires);
					retire->skinnedKeys = std::move(skinnedRetires);
				}
			}
			// スキニングの入力(上で結線層が求めたパレット・境界・LOD。求めていない World は何も出さない)。適用は、コマンドの後(下)。
			SkinFrameUpdate skinFrame{};
			if (attachment->Binding().TakePendingSkinFrame(skinFrame))
			{
				FramePacketWriter<SkinFramePacket> skin{ packets.Create<SkinFramePacket>(FrameSceneKey::Of(&attachment->Scene())) };
				skin->scene = &attachment->Scene();
				skin->update = std::move(skinFrame);
			}
		}

		// view ごとの入力: 今の視点・設定・時刻・scene と、追従後の寸法・履歴の世代を値で写す。要求(ピック・撮影)とデバッグ線も移す。
		void AddViewPackets(FramePacketSet& packets, ViewportContext& context, const uint64_t renderFrameIndex, const bool refreshViewFrameIndex)
		{
			if (refreshViewFrameIndex)
			{
				// 検証モードで先に前のパケットを消費した tick: tick の先頭で入れた描画フレーム番号は、もう消費済みのフレームのもの。
				context.SetFrameCount(renderFrameIndex);
			}
			// 視点: viewport の client に聞く(持ち主は client。viewport は写しを持たない)。カメラカットの番号も同じ client から
			// 同じ時点で読み、変わっていれば履歴の世代を進める(下で historyEpoch として写す)。
			if (const IViewportClient* const viewClient{ context.ViewClient() })
			{
				context.ConsumeCameraCut(viewClient->CameraCutSerial());
			}
			const CameraState* const camera{ context.Camera() };
			RenderScene* const scene{ context.Scene() };
			{
				FramePacketWriter<ViewFramePacket> view{ packets.Create<ViewFramePacket>(context.Id()) };
				view->viewport = context.Id();
				view->outputWidth = context.GetViewport().Width();
				view->outputHeight = context.GetViewport().Height();
				view->hasCamera = camera != nullptr;
				if (camera != nullptr)
				{
					view->camera = *camera;
				}
				view->scene = scene;
				view->sceneEpoch = scene != nullptr ? scene->Epoch() : 0;
				view->frameCount = context.FrameCount();
				view->timeSeconds = context.TimeSecondsPrecise();
				view->settings = context.Settings();
				view->historyEpoch = context.History().epoch;
			}
			context.NoteSubmittedCamera(camera); // ゲーム側の控え(画面に出ている絵と同じカメラで解く入力処理用)

			// ポストプロセスの基底(基底を持つ view だけ。毎フレーム、持ち主の今の値を写す = 入力。描画側は持ち越さない)。
			if (const PostProcessSnapshot* const base{ context.PostProcessBase() })
			{
				FramePacketWriter<PostProcessFramePacket> postProcess{ packets.Create<PostProcessFramePacket>(context.Id()) };
				postProcess->base.CopyFrom(*base);
			}
			uint32_t pickX{ 0 };
			uint32_t pickY{ 0 };
			// 要求(ピック・撮影): viewport に置かれた未処理の要求を、要求のフレームパケットへ移す。
			if (context.TakePickRequest(pickX, pickY))
			{
				FramePacketWriter<PickRequestFramePacket> pick{ packets.Create<PickRequestFramePacket>(context.Id()) };
				pick->x = pickX;
				pick->y = pickY;
			}
			if (context.TakeCaptureRequest())
			{				packets.Create<CaptureRequestFramePacket>(context.Id()).Register();
			}
			// デバッグ線: view が描くシーンごとに 1 回だけ、公開済みの線分(上の PublishDebugDraw)を写す。
			if (scene != nullptr && packets.Find<DebugLinesFramePacket>(FrameSceneKey::Of(scene)) == nullptr)
			{
				const TArray<DebugLineSegment>& published{ scene->DebugLines().PublishedSegments() };
				const Span<DebugLineSegment> copy{ packets.AllocateArray<DebugLineSegment>(published.Num()) };
				for (size_t i{ 0 }; i < copy.size(); ++i)
				{
					new (&copy[i]) DebugLineSegment{ published[static_cast<TArray<DebugLineSegment>::SizeType>(i)] };
				}
				packets.Create<DebugLinesFramePacket>(FrameSceneKey::Of(scene))->lines = Span<const DebugLineSegment>{ copy.data(), copy.size() };
			}
		}

		// 適用: コマンドを保持型シーンへ流す(描画側の仕事。今は公開の直後に同じスレッドで行う。重ねる段では描画の連鎖の先頭)。
		// 描画シーンへの書き込みなので同期点の窓を開く(RenderSceneWriteGate)。
		void ApplyPublishedFrame(RenderSystem& renderSystem, const FramePacketSet& published)
		{
			// コマンドを、積んだ順に適用する(資産の退役・スキニングの入力より前)。
			{
				const RenderSceneSyncWindowScope applyWindow{};
				(void)ApplyRenderCommands(renderSystem, published);
			}

			// メッシュの準備の要求を描画側の待ち行列へ渡す(作るのは次の描画フレームの頭 = RenderMeshSystem::BeginFrame)。
			for (const MeshPrepareFramePacket& prepare : published.All<MeshPrepareFramePacket>())
			{
				ApplyMeshPrepare(renderSystem, prepare);
				published.MarkApplied(prepare);
			}
			// 消えた世代の GPU 実体を退役させる(全 scene の更新の後 = その世代を指す描画物はもう無い)。
			for (const MeshRetireFramePacket& retire : published.All<MeshRetireFramePacket>())
			{
				ApplyMeshRetire(renderSystem, retire);
				published.MarkApplied(retire);
			}

			// スキニングの入力を書く(scene の更新の後 = 今フレームに足されたスキンメッシュは作られている)。
			for (const SkinFramePacket& skin : published.All<SkinFramePacket>())
			{
				if (skin.scene != nullptr && renderSystem.IsLiveScene(skin.scene, skin.update.sceneEpoch))
				{
					const RenderSceneSyncWindowScope applyWindow{};
					(void)ApplySkinFrame(*skin.scene, skin.update);
				}
			}
		}
	}

	void EngineLoop::KickRenderChain()
	{
		UiApplication* const app{ UiApplication::GetInstance() };
		if (app == nullptr || app->IsExitRequested())
		{
			return; // 終了要求が来ている = 描かない(公開したフレームは、次の同期点 / Shutdown が描かずに捨てる)
		}
		if (!_renderChain)
		{
			if (!_renderSystem)
			{
				return;
			}
			_renderChain = std::make_unique<RenderChain>(_renderSystem->GetDevice());
		}
		// UI(ImGui)の構築はゲーム側の処理(コンソールの実行・デバッグ表示がゲーム側の状態を読む)= 描画へ渡す前に、ここで済ませる。
		app->BuildWindowUi();
		_renderChain->Kick();
		_renderChainKicked = true;
	}

	void EngineLoop::WaitRenderChain()
	{
		if (_renderChain)
		{
			const double waited{ _renderChain->Wait() };
			if (waited > 0.0)
			{
				_phaseTimer->Move(FramePhase::Sim, FramePhase::RenderWait, waited * 1000.0);
			}
		}
	}

	void EngineLoop::CompletePublishedFrame(const bool pumpMessages)
	{
		if (!_publishedFramePending || _completingPublishedFrame)
		{
			return;
		}
		_completingPublishedFrame = true;
		const bool kicked{ _renderChainKicked };
		if (kicked)
		{
			FinishRenderChainFrame(); // 描画の連鎖へ渡してある = 完了を待つ
		}
		else
		{
			RenderPublishedFrame(pumpMessages); // 渡していない(検証モード / 重ねるモードへ切り替えた直後 / 終了要求で蹴らなかった)= ここで描く
		}
		// 描画側が描画フレームを閉じていない = 描いていない(終了要求)。その場合は退役ではなく、描かずに捨てる。
		RetireFramePacket(/*discard=*/_renderSystem && _renderSystem->IsInRenderFrame());
		// 次の描画フレームを開く(このあとの Extract が積む転送・スキニングの入力は、次に描くフレームのもの)。
		if (_renderSystem && !_renderSystem->IsInRenderFrame())
		{
			_renderSystem->BeginRenderFrame();
		}
		if (kicked && _renderSystem)
		{
			// tick の頭で配らなかった結果(ピック・撮影・メッシュの準備)を、ここで配る(描画は止まっている。この後の同期点が使える)。
			DeliverFrameResults();
		}
		_publishedFramePending = false;
		_completedPublishedFrameThisTick = true;
		_completingPublishedFrame = false;
	}

	void EngineLoop::FinishRenderChainFrame()
	{
		WaitRenderChain();
		_renderChainKicked = false;
		if (UiRenderer* renderer{ UiApplication::GetInstance()->GetRenderer() })
		{
			// 描画の所要時間(描画の連鎖のスレッドで測った値。待ちを含む)。sim と並行なので、位相の合計はフレーム時間を超えうる。
			_phaseTimer->Add(FramePhase::Render, _renderChain ? _renderChain->renderSeconds * 1000.0 : 0.0);
			(void)renderer->ConsumeBlockedSeconds();
			_phaseTimer->AddGpuFrameMs(renderer->LatestGpuFrameMs());
		}
		// 描画の CPU 内訳は描画の連鎖が書いた = 連鎖が止まっているここで締める。
		RenderPhaseStats::EndFrame();
	}

	void EngineLoop::RenderPublishedFrame(const bool pumpMessages)
	{
		// OSメッセージのポンプと描画処理を実行。描画(UiRenderer)は公開済みのフレームパケットと描画側の状態だけを読む。
		// pumpMessages = false: OS メッセージは処理しない(tick の頭で済ませた / フレームの途中の窓 / バリアから呼ばれた)。
		_phaseTimer->Begin(FramePhase::Render);
		if (pumpMessages)
		{
			UiApplication::GetInstance()->Tick();
		}
		else if (UiApplication* const app{ UiApplication::GetInstance() }; !app->IsExitRequested())
		{
			app->BuildWindowUi();
			app->DrawWindows();
		}

		_phaseTimer->Begin(FramePhase::PostRender);
		if (UiRenderer* renderer{ UiApplication::GetInstance()->GetRenderer() })
		{
			_phaseTimer->Move(FramePhase::Render, FramePhase::RenderWait, renderer->ConsumeBlockedSeconds() * 1000.0);
			// GPU 壁時計: UiRenderer::BeginFrame(Tick の中)が MaxFramesInFlight 前のフレームの計測を回収した値。
			// Tick の後に読む = 今フレームで回収した値(0 = 未回収。平均に数えない)。
			_phaseTimer->AddGpuFrameMs(renderer->LatestGpuFrameMs());
		}
	}

	void EngineLoop::ExtractFrame(const float deltaSeconds, const uint64_t renderFrameIndex, const bool refreshViewFrameIndex)
	{
		if (!_frameHandoff)
		{
			_frameHandoff = std::make_unique<FrameHandoff>();
		}
		UiRenderer* const renderer{ UiApplication::GetInstance()->GetRenderer() };
		const FrameWorlds worlds{ ResolveFrameWorlds(_worldContext) };

		// ---- 1. 保持型シーンへの変更 ----
		FlushChangedEntities(worlds);

		// ---- 2. 毎フレームの入力(スキニング)----
		UpdateSkinnedFrames(worlds, _worldContext, _viewports, _mainViewportId, renderFrameIndex);

		// 画面フェードをメイン viewport の設定へ写す(view の入力を写す前)。ゲーム側の更新だが、暗転明けの先読みが
		// 今フレームに結線されたメッシュを見る必要があるので、上の flush より後に置く。
		if (_viewPresentation)
		{
			_viewPresentation->Update(deltaSeconds);
		}

		// デバッグ描画を描画入力として公開する(今フレームの生産者 = 各位相の tick と PreDraw の VisualizeWorld は発行済み)。
		// 公開と同時に寿命を進める(one-shot 消去・timed 減衰)。以後に積まれた線分は次フレームの公開に載る。
		if (_renderSystem)
		{
			_renderSystem->PublishDebugDraw(deltaSeconds);
		}

		// ---- 3. viewport の寸法 ----
		_framePacketDrawItems.clear();
		if (renderer != nullptr)
		{
			renderer->GatherViewportDrawItems(_framePacketDrawItems);
		}
		ResizeViewportsToDrawItems(_viewports, _framePacketDrawItems);

		// ---- 4. フレームパケットの組み立て(値を写すだけ)----
		FramePacketSet& packets{ _frameHandoff->BeginBuild(_frameCount, _timeSeconds, deltaSeconds) };
		AddSceneUpdatePackets(packets, worlds.editorRender);
		AddSceneUpdatePackets(packets, worlds.gameRender);
		for (WorldRenderAttachment* const attachment : WorldRenderAttachment::Live())
		{
			if (worlds.IsAuxiliary(attachment))
			{
				AddSceneUpdatePackets(packets, attachment);
			}
		}

		// ギズモの見た目(PreDraw の PublishDrawState の公開値)。
		packets.Create<GizmoFramePacket>()->state = TransformGizmo::Get().PublishedDrawState();

		for (ViewportContext& context : _viewports)
		{
			AddViewPackets(packets, context, renderFrameIndex, refreshViewFrameIndex);
		}

		// ゲーム UI(PreDraw で paint 済みの DrawList)をウィンドウごとに値で写す。以後、描画はゲーム側の DrawList を読まない。
		if (renderer != nullptr)
		{
			renderer->BuildGameUiFramePackets(packets);
		}

		// 保持型の物への変更のコマンド(ライト・静的メッシュ・髪。全 scene で 1 本。上の flush で結線層が積んだ分)を、列ごと載せる。
		// 以後にゲーム側が積むコマンドは、次のフレームの列に入る。
		if (_renderSystem)
		{
			PublishRenderCommands(*_renderSystem, packets);
		}

		// ---- 5. 公開 ----
		_frameHandoff->Publish();
		// ここから退役まで、描画はこのフレームの入力を読む = CVar への書き込みを溜める(描画は 1 フレームの間ずっと同じ値を読む)。
		ConsoleRegistry::Get().SetDeferWrites(true);
		const FramePacketSet* const published{ _frameHandoff->Published() };

		// ---- 6. 適用 ----
		// 描画の連鎖が別にある時(r.FramePacket.Overlap)にゲームスレッドがここを走らせた回数は、ゲートが数える(§7-7 の段 B0)。
		const RenderChainWorkScope applyAsRenderSide{ u8"EngineLoop::ExtractFrame(適用)" };
		if (_renderSystem)
		{
			ApplyPublishedFrame(*_renderSystem, *published);
		}

		// ---- 7. 積まれた転送の submit ----
		// フレーム中に積まれたバッチ転送(メッシュ VB/IB・スキン済み VB ヘッダ等)を描画発行の直前に 1 回だけ submit する
		// (同一 Graphics キューの FIFO 順序が描画前の完了を保証する)。位置は **scene の更新とスキニングの入力の適用 / FlushChangedEntities /
		// PreRender より後**: それらが積む転送(SetFrameBounds の dst 量子化ヘッダ、Acquire の VB ヘッダ)を今フレームの描画が読むため。
		if (_renderSystem)
		{
			_renderSystem->GetUploads().Flush();
		}

		if (renderer != nullptr)
		{
			renderer->SetFramePackets(published);
		}
	}

	void EngineLoop::DeliverFrameResults()
	{
		if (!_frameResults)
		{
			_frameResults = std::make_unique<FrameResults>();
		}
		if (_renderSystem)
		{
			CollectPickResults(*_renderSystem, *_frameResults);
			// メッシュの GPU への準備の結果は、頼んだ結線層へ配る(viewport 宛てではない)。結線層は次の同期点で、
			// その資産を待っていた entity を結び直す。
			CollectMeshPreparationResults(*_renderSystem, *_frameResults);
			if (!_frameResults->preparedMeshes.empty())
			{
				const Span<const RenderMeshSystem::PrepareResult> prepared{
					_frameResults->preparedMeshes.data(), _frameResults->preparedMeshes.size() };
				// 全部の World の結線層へ(プレビュー・サムネイルも同じ同期点に乗るので、準備を頼む。自分が頼んでいない結果は読み飛ばす)。
				for (WorldRenderAttachment* const render : WorldRenderAttachment::Live())
				{
					render->Binding().OnMeshPreparationResults(prepared);
				}
			}
		}
		if (UiRenderer* const renderer{ UiApplication::GetInstance()->GetRenderer() })
		{
			renderer->CollectCaptureResults(*_frameResults);
			renderer->DeliverScreenshotNotifications(); // 窓のスクリーンショットの完了も、ここ(ゲーム側)で知らせる
		}
		(void)zen::DeliverFrameResults(*_frameResults, _viewports); // 宛先の viewport がもう無い結果は捨てる
	}

	void EngineLoop::RetireFramePacket(const bool discard)
	{
		if (!_frameHandoff || _frameHandoff->Published() == nullptr)
		{
			return; // このフレームは公開していない
		}
		if (UiRenderer* const renderer{ UiApplication::GetInstance()->GetRenderer() })
		{
			renderer->SetFramePackets(nullptr);
		}
		if (discard)
		{
			_frameHandoff->Discard(); // 描かずに捨てる(終了時)。未適用の変更は描画側の状態ごと捨てる
		}
		else
		{
			_frameHandoff->Retire();
		}
		// 描画はフレームの入力を読み終えた = 溜めた CVar の書き込みを積んだ順に適用する(変更通知もここで飛ぶ)。
		ConsoleRegistry::Get().FlushDeferredWrites();
	}
}
