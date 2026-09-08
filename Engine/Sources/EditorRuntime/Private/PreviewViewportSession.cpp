#include <ZnEditorRuntime/PreviewViewportSession.h>
#include <ZnCore/Math/MathUtility.h>
#include <ZnEditorRuntime/EditorViewportClient.h> // CreateEditorViewportClient(具象 orbit)

#include "StaticMeshPreviewController.h"
#include "PrefabPreviewController.h"
#include "MaterialPreviewController.h"
#include "AnimationPreviewController.h"
#include <ZnAppCore/PlatformBase/InputReply.h>
#include <ZnAppCore/PlatformBase/InputTypes.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnEngine/Assets/AssetId.h>
#include <ZnEngine/Assets/Resource.h>

#include <ZnRenderIntegration/PreviewScene.h>
#include <ZnRenderIntegration/WorldRenderAttachment.h>
#include <ZnRenderIntegration/RenderResourceBridge.h>

#include <ZnEngine/Assets/ResTextureCube.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnRenderer/TextureRenderResource.h>

#include <ZnEngine/IViewportClient.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnEngine/ViewportDrawItem.h>

#include <ZnUi/UiApplication.h>    // UiApplication / WindowCreateInfo
#include <ZnCore/Misc/CommandLine.h> // --embedded(offscreen 生成でフラッシュ防止)
#include <ZnUi/UiRenderer.h>
#include <ZnUi/Widgets/UiWindow.h> // make_shared に完全型が要る
#include <ZnAppCore/Window.h>      // PlatformBaseWindow::GetClientSize / GetWindowHandle
#include <ZnAppCore/PlatformBase/WindowEventListener.h>

#include <ZnCore/Containers/Span.h>
#include <ZnCore/Logging/Log.h>
#include <ZnRhi/RhiTypes.h> // rhi::InvalidBindlessIndex

#include <ZnEngine/CameraState.h> // クリック → カメラレイ(ボーンピック)
#include <ZnRenderCore/ViewAxesWidget.h> // 軸ナビ上のクリックをピックへ回さない
#include <cmath>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogPreviewViewport, Info, All);
	}

	/**
	* セッションの実体。窓は per-window 描画経路の「全面 1 item を発行する普通の窓」で、
	* 入力は第 2 窓のイベント直結アダプタ(orbit client+リサイズの swapchain 追従+クローズ要求)。
	*/
	struct PreviewViewportSession::State final
	{
		struct InputAdapter final : IWindowEventListener
		{
			IWindowEventListener* clientListener{ nullptr }; // orbit client の listener(非所有)
			UiRenderer* renderer{ nullptr };                 // swapchain リサイズ追従(非所有)
			PreviewViewportSession* owner{ nullptr };        // クリックピックの届け先(非所有)
			bool closeRequested{ false };                    // 所有者(subsystem)が Tick 冒頭で消費

			// クリック判定(左ボタンの押下→ほぼ動かず離す)。orbit の左ドラッグと共存させるため、
			// 押している間の移動量がしきい値未満のときだけ「クリック」としてピックへ回す。
			float lastX{ 0.0f };
			float lastY{ 0.0f };
			bool leftPressed{ false };
			float dragDistance{ 0.0f };

			void OnWindowResized(PlatformBaseWindow& window, uint32_t newWidth, uint32_t newHeight) override
			{
				if (renderer != nullptr)
				{
					renderer->OnWindowResized(window, newWidth, newHeight);
				}
			}
			InputReply OnMouseMove(PlatformBaseWindow& window, float x, float y) override
			{
				if (leftPressed)
				{
					dragDistance += std::abs(x - lastX) + std::abs(y - lastY);
				}
				lastX = x;
				lastY = y;
				return clientListener != nullptr ? clientListener->OnMouseMove(window, x, y) : InputReply::Unhandled();
			}
			InputReply OnMouseButton(PlatformBaseWindow& window, MouseButton button, bool pressed, KeyModifier modifiers) override
			{
				if (button == MouseButton::Left)
				{
					if (pressed)
					{
						leftPressed = true;
						dragDistance = 0.0f;
					}
					else if (leftPressed)
					{
						leftPressed = false;
						if (dragDistance < 5.0f && owner != nullptr)
						{
							owner->HandleViewportClick(lastX, lastY);
						}
					}
				}
				return clientListener != nullptr ? clientListener->OnMouseButton(window, button, pressed, modifiers) : InputReply::Unhandled();
			}
			InputReply OnMouseWheel(PlatformBaseWindow& window, float deltaX, float deltaY) override
			{
				return clientListener != nullptr ? clientListener->OnMouseWheel(window, deltaX, deltaY) : InputReply::Unhandled();
			}
			InputReply OnKey(PlatformBaseWindow& window, Key key, bool pressed) override
			{
				return clientListener != nullptr ? clientListener->OnKey(window, key, pressed) : InputReply::Unhandled();
			}
			InputReply OnChar(PlatformBaseWindow& window, uint32_t codepoint) override
			{
				return clientListener != nullptr ? clientListener->OnChar(window, codepoint) : InputReply::Unhandled();
			}
			void OnFocusChanged(PlatformBaseWindow& window, bool focused) override
			{
				if (clientListener != nullptr)
				{
					clientListener->OnFocusChanged(window, focused);
				}
			}
			bool OnCloseRequested(PlatformBaseWindow&) override
			{
				closeRequested = true; // 所有者のクローズ手順へ(HAL は何もしない)
				return true;
			}
		};

		std::shared_ptr<UiWindow> window{};
		std::unique_ptr<PreviewScene> scene{};
		std::unique_ptr<IViewportClient> client{};
		std::unique_ptr<StaticMeshPreviewController> meshController{};
		std::unique_ptr<PrefabPreviewController> prefabController{};
		std::unique_ptr<MaterialPreviewController> materialController{};
		std::unique_ptr<AnimationPreviewController> animController{};
		ViewportId viewportId{ ViewportId::invalid() };
		InputAdapter adapter{};
		bool environmentEnabled{ true };
		float environmentYawDegrees{ 0.0f };  // preview.envrot
		float environmentIntensity{ 1.0f };   // preview.envintensity
		bool collisionVisible{ false }; // 内包コリジョンのワイヤ表示(preview.collision)
		int32_t skinnedLod{ -1 };       // スキンメッシュ LOD 強制(preview.lod。-1=自動)
		// cooked TextureCube 環境(ファイル直読みより優先)。pending はロード完了までポーリング。
		Guid pendingEnvironmentCube{};
		uint32_t environmentCubeSrv{ rhi::InvalidBindlessIndex };
	};

	PreviewViewportSession::PreviewViewportSession(RenderSystem& renderSystem, ResourceManager& resources,
		ViewportContextRegistry& viewports)
		: _renderSystem{ renderSystem }
		, _resources{ resources }
		, _viewports{ viewports }
	{
	}

	PreviewViewportSession::~PreviewViewportSession()
	{
		if (_state != nullptr && _state->viewportId != ViewportId::invalid())
		{
			_viewports.erase(_state->viewportId); // 破棄済みシーンを指す context を残さない
			_renderSystem.DestroyViewportPipeline(_state->viewportId.raw);
			_renderSystem.DestroyViewState(_state->viewportId.raw); // 履歴 GPU 実体は遅延解放に乗る
		}
		// 窓(shared_ptr)は UiApplication のウィンドウリストが所有を続け、UiApplication::Shutdown で死ぬ。
		// テクスチャ等の GPU 実体は rhi の遅延解放(フェンス完了待ち)に乗る。
	}

	void PreviewViewportSession::EnsureState()
	{
		if (_state != nullptr)
		{
			return;
		}
		_state = std::make_unique<State>();
		_state->scene = std::make_unique<PreviewScene>(_renderSystem, _resources);
		_state->meshController = std::make_unique<StaticMeshPreviewController>(*_state->scene, _resources);
		_state->prefabController = std::make_unique<PrefabPreviewController>(*_state->scene, _resources);
		_state->materialController = std::make_unique<MaterialPreviewController>(*_state->scene, _resources);
		_state->animController = std::make_unique<AnimationPreviewController>(*_state->scene, _resources);
	}

	void PreviewViewportSession::EnsureWindowOpen()
	{
		EnsureState();
		if (_state->window != nullptr)
		{
			_state->window->Show(); // 再表示(CreateViewport は冪等=swapchain を再生成しない)
			return;
		}

		_state->window = std::make_shared<UiWindow>();
		_state->window->SetSwapChainWaitable(false); // ペーシングゲートはメイン窓の 1 本
		WindowCreateInfo createInfo{};
		createInfo.width = 960;
		createInfo.height = 540;
		createInfo.title = u8"Zen Asset Preview";
		// メイン窓と同じく、エディタ埋め込み時は画面外に生成して SetParent 前のフラッシュを防ぐ。
		createInfo.offscreen = CommandLine::Get().HasOption(u8"embedded");
		UiApplication::GetInstance()->AddWindow(_state->window, createInfo);

		_state->viewportId = _viewports.emplace();
		ViewportContext* context{ _viewports.get(_state->viewportId) };
		context->SetId(_state->viewportId);
		context->SetScene(&_state->scene->Scene());
		// パイプライン+view 状態を viewport 生成時に明示生成する(初回フレームから状態が存在する)。
		// グリッドは残しつつギズモは積まない(ギズモはグローバル=メインの選択がプレビューへ漏れる)。
		// SSR も積まない(テンポラル収束アーティファクトが静的プレビューでは目立つだけ。反射は
		// プローブ→スカイのフォールバックが担う)。
		// 表示モードは per-view の ViewMode(preview.viewmode)が唯一の真実 — メインビューポートの
		// 表示モード変更はここへ波及しない(グローバル系統は存在しない)。
		// applyGlobalPathTracer=false: r.PathTracer(グローバル)はプレビューへ波及させない。
		(void)_renderSystem.GetOrCreateViewportPipeline(_state->viewportId.raw,
			RenderPipelineDesc{ .editorOverlays = true, .showGizmo = false, .enableSsr = false,
				.applyGlobalPathTracer = false });
		(void)_renderSystem.GetOrCreateViewState(_state->viewportId.raw);
		// プレビューは固定露出(カメラ移動で明るさが揺れない)。
		context->Settings().exposure = ExposureSettings{ ExposureMode::Manual }; // EV は既定(物理 EV100)
		// プレビューシーンの照明用ライト等に開発アイコンを出さない(アセットを見る窓なので既定 OFF)。
		context->Settings().showEditorIcons = false;

		_state->client = CreateEditorViewportClient(); // orbit(具象は同モジュール=factory 注入は不要)
		_state->client->SetViewport(_state->viewportId);
		context->SetCamera(&_state->client->Camera());
		_state->adapter.clientListener = _state->client->InputListener();
		_state->adapter.renderer = UiApplication::GetInstance()->GetRenderer();
		_state->adapter.owner = this; // クリックピック(アニメプレビューのボーン選択)の届け先
		// 入力は共有 InputRouter を迂回して直結(teardown は SetEventListener(nullptr) が先=生ポインタ契約)。
		_state->window->GetPlatformWindow()->SetEventListener(&_state->adapter);
		ZEN_LOG(LogPreviewViewport, Info, u8"アセットプレビュー窓を生成しました(viewport={Id})",
			_state->viewportId.raw);
	}

	void PreviewViewportSession::Hide()
	{
		if (_state != nullptr && _state->window != nullptr)
		{
			_state->window->Hide(); // 非可視=UiApplication の描画ループから外れる(Present しない)
		}
	}

	bool PreviewViewportSession::ConsumeWindowCloseRequest()
	{
		if (_state != nullptr && _state->adapter.closeRequested)
		{
			_state->adapter.closeRequested = false;
			return true;
		}
		return false;
	}

	uint64_t PreviewViewportSession::WindowHandle() const
	{
		if (_state == nullptr || _state->window == nullptr)
		{
			return 0;
		}
		return reinterpret_cast<uint64_t>(_state->window->GetPlatformWindow()->GetWindowHandle());
	}

	// Show* は必ず「他型コントローラの片付け → 自型の表示」。窓プールは型を跨いで再利用される
	// (例: StaticMesh を見ていた窓を Material エディタが掴む)ため、片付けを怠ると前回の
	// メッシュ/球/Prefab が新しい表示に重なって映る。

	void PreviewViewportSession::ShowStaticMesh(const Guid& meshGuid, const uint64_t requestId)
	{
		EnsureState();
		_state->prefabController->Hide();
		_state->materialController->Hide();
		_state->animController->Hide();
		_state->meshController->ShowMesh(meshGuid, requestId);
	}

	void PreviewViewportSession::ShowSkinnedMesh(const Guid& meshGuid, const uint64_t requestId)
	{
		EnsureState();
		_state->prefabController->Hide();
		_state->materialController->Hide();
		_state->animController->Hide();
		_state->meshController->ShowSkinnedMesh(meshGuid, requestId);
	}

	void PreviewViewportSession::ShowPrefab(const Guid& prefabGuid, const uint64_t requestId)
	{
		EnsureState();
		_state->meshController->Hide();
		_state->materialController->Hide();
		_state->animController->Hide();
		_state->prefabController->ShowPrefab(prefabGuid, requestId);
	}

	void PreviewViewportSession::ShowMaterial(const Guid& materialGuid, const uint64_t requestId)
	{
		EnsureState();
		_state->meshController->Hide();
		_state->prefabController->Hide();
		_state->animController->Hide();
		_state->materialController->ShowMaterial(materialGuid, requestId);
	}

	void PreviewViewportSession::ShowSkeleton(const Guid& skeletonGuid, const uint64_t requestId)
	{
		EnsureState();
		_state->meshController->Hide();
		_state->prefabController->Hide();
		_state->materialController->Hide();
		_state->animController->ShowSkeleton(skeletonGuid, requestId);
	}

	void PreviewViewportSession::ShowAnimClip(const Guid& skeletonGuid, const Guid& clipGuid,
		const Guid& skinnedMeshGuid, const uint64_t requestId)
	{
		EnsureState();
		_state->prefabController->Hide();
		_state->materialController->Hide();
		if (skinnedMeshGuid.IsValid())
		{
			// 見た目: 同 FBX 由来の SkinnedMesh を重ねる(エンティティ管理は meshController を再利用。
			// refocus=false — カメラフレーミングは anim コントローラの bind pose fit が担う)。
			// palette は毎フレーム UpdateAndDraw の UpdateSkinnedFrames が animController から引く。
			_state->meshController->ShowSkinnedMesh(skinnedMeshGuid, requestId, /*refocus*/ false);
		}
		else
		{
			_state->meshController->Hide();
		}
		_state->animController->ShowClip(skeletonGuid, clipGuid, requestId);
	}

	void PreviewViewportSession::SetAnimPlaybackState(const bool playing, const bool loop, const float rate,
		const float time, const uint32_t seekSeq, const uint64_t selectedJointPathHash)
	{
		EnsureState();
		_state->animController->SetPlaybackState(playing, loop, rate, time, seekSeq, selectedJointPathHash);
	}

	bool PreviewViewportSession::ConsumeAnimDocument(AnimPreviewDocumentInfo& outInfo)
	{
		return _state != nullptr && _state->animController != nullptr
			&& _state->animController->ConsumeReadyDocument(outInfo);
	}

	bool PreviewViewportSession::ConsumeAnimTimeChanged(float& outTime, bool& outPlaying)
	{
		return _state != nullptr && _state->animController != nullptr
			&& _state->animController->ConsumeTimeChanged(outTime, outPlaying);
	}

	bool PreviewViewportSession::ConsumeAnimJointPicked(uint64_t& outPathHash)
	{
		return _state != nullptr && _state->animController != nullptr
			&& _state->animController->ConsumePickedJoint(outPathHash);
	}

	void PreviewViewportSession::HandleViewportClick(const float x, const float y)
	{
		if (_state == nullptr || _state->client == nullptr || _state->animController == nullptr
			|| _state->window == nullptr)
		{
			return;
		}
		// 右上の座標軸ナビ上のクリックはカメラ操作(軸スナップ)— ボーンピックへ回さない。
		if (GetViewAxesHover(_state->viewportId.raw) != kViewAxesHitNone)
		{
			return;
		}
		uint32_t width{ 0 };
		uint32_t height{ 0 };
		_state->window->GetPlatformWindow()->GetClientSize(width, height);
		if (width == 0 || height == 0)
		{
			return;
		}
		// クリック位置 → カメラレイ(BuildRenderView と同じ縦 FOV+アスペクトの透視前提)。
		const CameraState& camera{ _state->client->Camera() };
		const float ndcX{ x / static_cast<float>(width) * 2.0f - 1.0f };
		const float ndcY{ 1.0f - y / static_cast<float>(height) * 2.0f };
		const float tanHalfFov{ std::tan(camera.fovYRadians * 0.5f) };
		const float aspect{ static_cast<float>(width) / static_cast<float>(height) };
		const Vector3f direction{ (camera.Forward()
			+ camera.Right() * (ndcX * tanHalfFov * aspect)
			+ camera.Up() * (ndcY * tanHalfFov)).NormalizedUnsafe() };
		_state->animController->PickJoint(camera.position, direction);
	}

	void PreviewViewportSession::SetViewMode(const ViewMode mode)
	{
		if (_state == nullptr || _state->viewportId == ViewportId::invalid())
		{
			return;
		}
		if (ViewportContext* context{ _viewports.get(_state->viewportId) })
		{
			context->Settings().viewMode = mode;
		}
	}

	void PreviewViewportSession::SetEnvironmentEnabled(const bool enabled)
	{
		if (_state == nullptr)
		{
			return;
		}
		_state->environmentEnabled = enabled;
		if (_state->environmentCubeSrv != rhi::InvalidBindlessIndex)
		{
			_state->scene->SetEnvironmentCube(
				enabled ? _state->environmentCubeSrv : rhi::InvalidBindlessIndex);
		}
	}

	void PreviewViewportSession::SetEnvironmentRotation(const float degrees)
	{
		if (_state == nullptr)
		{
			return;
		}
		_state->environmentYawDegrees = degrees;
		_state->scene->SetEnvironmentTransform(degrees * (Math::Pi / 180.0f), _state->environmentIntensity);
	}

	void PreviewViewportSession::SetEnvironmentIntensity(const float intensity)
	{
		if (_state == nullptr)
		{
			return;
		}
		_state->environmentIntensity = intensity;
		_state->scene->SetEnvironmentTransform(_state->environmentYawDegrees * (Math::Pi / 180.0f), intensity);
	}

	void PreviewViewportSession::SetEnvironmentBackgroundVisible(const bool visible)
	{
		if (_state == nullptr || _state->viewportId == ViewportId::invalid())
		{
			return;
		}
		if (ViewportContext* context{ _viewports.get(_state->viewportId) })
		{
			context->Settings().showEnvironmentBackground = visible;
		}
	}

	void PreviewViewportSession::SetEnvironmentBackgroundBlur(const float mip)
	{
		if (_state == nullptr || _state->viewportId == ViewportId::invalid())
		{
			return;
		}
		if (ViewportContext* context{ _viewports.get(_state->viewportId) })
		{
			context->Settings().environmentBackgroundBlur = mip < 0.0f ? 0.0f : mip;
		}
	}

	void PreviewViewportSession::SetCollisionVisible(const bool visible)
	{
		if (_state != nullptr)
		{
			_state->collisionVisible = visible;
		}
	}

	void PreviewViewportSession::SetSkinnedLod(const int32_t lod)
	{
		if (_state != nullptr)
		{
			_state->skinnedLod = lod;
		}
	}

	void PreviewViewportSession::SetCollisionOverride(std::vector<float> pointsXyz,
		std::vector<uint32_t> hullPointCounts, std::vector<uint32_t> indices,
		std::vector<uint32_t> hullIndexCounts)
	{
		EnsureState();
		_state->meshController->SetCollisionOverride(std::move(pointsXyz), std::move(hullPointCounts),
			std::move(indices), std::move(hullIndexCounts));
	}

	bool PreviewViewportSession::IsShowingMesh(const Guid& meshGuid) const
	{
		// 「メッシュ」の名は歴史的経緯 — 実際は全コントローラの表示コンテキスト(mesh/prefab/material/
		// skeleton/clip)を横断して問い合わせる(再 cook リロードの対象判定)。
		return _state != nullptr
			&& ((_state->meshController != nullptr && _state->meshController->IsShowing(meshGuid))
				|| (_state->prefabController != nullptr && _state->prefabController->IsShowing(meshGuid))
				|| (_state->materialController != nullptr && _state->materialController->IsShowing(meshGuid))
				|| (_state->animController != nullptr && _state->animController->IsShowing(meshGuid)));
	}

	void PreviewViewportSession::RefreshMesh()
	{
		if (_state != nullptr && _state->meshController != nullptr)
		{
			_state->meshController->Refresh();
		}
		if (_state != nullptr && _state->prefabController != nullptr)
		{
			_state->prefabController->Refresh();
		}
		if (_state != nullptr && _state->materialController != nullptr)
		{
			_state->materialController->Refresh();
		}
		if (_state != nullptr && _state->animController != nullptr)
		{
			_state->animController->Refresh();
		}
	}

	bool PreviewViewportSession::HasEnvironmentMap() const
	{
		return _state != nullptr && _state->environmentCubeSrv != rhi::InvalidBindlessIndex;
	}

	void PreviewViewportSession::ShowEnvironmentCube(const Guid& cubeGuid)
	{
		EnsureState();
		_state->pendingEnvironmentCube = cubeGuid;
		const AssetId id{ cubeGuid };
		_resources.RequestRoots(Span<const AssetId>{ &id, 1 });
	}

	void PreviewViewportSession::UpdateAndDraw(const float deltaSeconds)
	{
		// per-window 経路の「普通の窓」なので、ここで item を出す以外に特別な描画はない。
		if (_state == nullptr || _state->window == nullptr || !_state->window->IsVisible())
		{
			return;
		}
		if (_state->client)
		{
			_state->client->Update(deltaSeconds);
		}
		_state->meshController->Update(_state->client.get());
		_state->prefabController->Update(_state->client.get());
		_state->materialController->Update(_state->client.get());
		// ポーズ供給の宛先はボーン描画より前に確定する(anim コントローラの Update が
		// 「メッシュ実体があるクリップはボーンを描かない」判定に使う)。
		_state->animController->SetDrivenEntity(_state->meshController->ShownEntity());
		_state->animController->Update(_state->client.get(), deltaSeconds);
		if (_state->collisionVisible)
		{
			_state->meshController->DrawCollision();
		}

		// 環境キューブ(cooked TextureCube)のロード完了ポーリング(メッシュと同じ pending パターン)。
		if (_state->pendingEnvironmentCube.IsValid())
		{
			const TResourcePtr<ResTextureCube> cube{
				_resources.TryGet<ResTextureCube>(AssetId{ _state->pendingEnvironmentCube }) };
			if (cube)
			{
				const uint32_t cubeSrv{
					_state->scene->RenderAttachment().Bridge().ResolveTextureCube(*cube) };
				if (cubeSrv != rhi::InvalidBindlessIndex)
				{
					_state->pendingEnvironmentCube = Guid{};
					_state->environmentCubeSrv = cubeSrv;
					if (_state->environmentEnabled)
					{
						_state->scene->SetEnvironmentCube(_state->environmentCubeSrv);
					}
					ZEN_LOG(LogPreviewViewport, Info,
						u8"プレビュー環境: TextureCube Ready(face={Face} mips={Mips})",
						cube->FaceSize(), cube->MipCount());
				}
			}
			// 未解決の間は待つだけ(パス登録後着・失敗の再試行は ResourceManager がイベント駆動で行う。
			// ルート要求は ShowEnvironmentCube が発行済み)。
		}
		// メッシュ統計オーバーレイ: 表示中 StaticMesh の TRI/VTX/UV を per-view 設定へ写す
		// (表示の真実は RenderViewSettings。他型コントローラ表示中/未解決は false=非表示)。
		if (ViewportContext* context{ _viewports.get(_state->viewportId) })
		{
			PreviewMeshStats stats{};
			const bool show{ _state->meshController->TryGetMeshStats(stats) };
			RenderViewSettings& settings{ context->Settings() };
			settings.showMeshStats = show;
			settings.meshStatsTriangleCount = stats.triangleCount;
			settings.meshStatsVertexCount = stats.vertexCount;
			settings.meshStatsUvChannelCount = stats.uvChannelCount;
		}

		// 変更検出の flush: プレビュー World は EngineLoop(editor/game)の flush 経路の外にいるため、
		// セッションが自分で消費する。コントローラ更新(セッター/解決マーク)より後・描画発行より前。
		_state->scene->RenderAttachment().Binding().FlushChangedEntities();

		// スキンフレーム確定(EngineLoop はアクティブ World しか UpdateSkinnedFrames を呼ばない=
		// プレビューはセッションが呼ぶ)。フレーム番号は ViewportContext の FrameCount =
		// EngineLoop が全 context へ配るエンジンフレーム番号(SkinningFeature::AddPasses の
		// dedupe が view.FrameIndex() と同一系列である必要がある — 独自カウンタは使わない)。
		// palette は animController(ISkinnedPoseSource)から引く: アニメ表示中はサンプル済みポーズ、
		// それ以外(SkinnedMesh ビューア等)は供給停止 → binder が identity(bind pose)へ戻す。
		// コントローラ更新(ポーズ確定)より後・描画発行より前。
		if (const ViewportContext* skinContext{ _viewports.get(_state->viewportId) })
		{
			// LOD 選択の視点はプレビューカメラ(自動=画面被覆率がゲームと同じ挙動になる)。
			// 強制は preview.lod(窓ごと)が最優先の視点別指定、r.SkinnedMesh.ForceLod は
			// グローバルデバッグとして binder 側でさらに上書きする。
			RenderSceneBinder::SkinnedLodView lodView{};
			if (_state->client != nullptr)
			{
				const CameraState& camera{ _state->client->Camera() };
				lodView.position = camera.position;
				lodView.tanHalfFovY = std::tan(camera.fovYRadians * 0.5f);
				lodView.valid = true;
			}
			lodView.forceLod = _state->skinnedLod;
			_state->scene->RenderAttachment().Binding().UpdateSkinnedFrames(
				skinContext->FrameCount(), _state->animController.get(), lodView);
		}

		uint32_t previewWidth{ 0 };
		uint32_t previewHeight{ 0 };
		_state->window->GetPlatformWindow()->GetClientSize(previewWidth, previewHeight);
		if (previewWidth > 0 && previewHeight > 0)
		{
			const ViewportDrawItem previewItem{ _state->viewportId, 0, 0, previewWidth, previewHeight };
			if (UiRenderer* renderer{ UiApplication::GetInstance()->GetRenderer() })
			{
				renderer->SetViewportDrawItems(
					*_state->window, Span<const ViewportDrawItem>{ &previewItem, 1 });
			}
		}
	}

	void PreviewViewportSession::EndFrame()
	{
		if (_state != nullptr && _state->scene != nullptr)
		{
			_state->scene->EndFrame(); // プレビュー World の retire も毎フレーム前進(非表示中も安全)
		}
	}

	void PreviewViewportSession::DetachInput()
	{
		// listener(生ポインタ)を UiApplication 破棄前に外す(以後の通知防止。アダプタ本体はセッションと一緒に死ぬ)。
		if (_state != nullptr && _state->window != nullptr && _state->window->GetPlatformWindow() != nullptr)
		{
			_state->window->GetPlatformWindow()->SetEventListener(nullptr);
		}
	}
}
