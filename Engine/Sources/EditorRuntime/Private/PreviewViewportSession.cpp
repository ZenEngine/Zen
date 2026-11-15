#include <ZnRenderer/ViewState.h>
#include <ZnRenderer/PostProcess/ExposureParams.h>
#include <ZnEditorRuntime/PreviewViewportSession.h>
#include <ZnCore/Math/MathUtility.h>
#include <ZnEditorRuntime/EditorViewportClient.h> // CreateEditorViewportClient(具象 orbit)

#include "StaticMeshPreviewController.h"
#include "PrefabPreviewController.h"
#include "MaterialPreviewController.h"
#include "EffectPreviewController.h"
#include "AnimationPreviewController.h"
#include "UiLayoutPreviewController.h"
#include <ZnAppCore/PlatformBase/InputReply.h>
#include <ZnAppCore/PlatformBase/InputTypes.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnEngine/Assets/ResourceId.h>
#include <ZnEngine/Assets/Resource.h>

#include <ZnRenderIntegration/PreviewScene.h>
#include <ZnEngine/Entity/World.h> // FlushPendingDestroys(unity の束ね方に依存しない)
#include <ZnRenderIntegration/WorldRenderAttachment.h>
#include <ZnRenderIntegration/RenderResourceBridge.h>

#include <ZnEngine/Assets/ResTextureCube.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnRenderer/TextureRenderResource.h>

#include <ZnEngine/IViewportClient.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderSceneWriteGate.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnEngine/ViewportDrawItem.h>

#include <ZnUi/UiApplication.h>    // UiApplication / WindowCreateInfo
#include <ZnCore/Misc/CommandLine.h> // --embedded(offscreen 生成でフラッシュ防止)
#include <ZnUi/UiRenderer.h>
#include <ZnUi/Widgets/UiWindow.h>
#include <ZnUi/UiRenderer.h>
#include <imgui.h>
#include <ZnCore/Memory/Memory.h> // make_shared に完全型が要る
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
			// false = マウスを orbit へ渡さない(UI レイアウトプレビュー: 左ボタンはノードの選択と移動、カメラは固定)。
			bool forwardMouseToClient{ true };

			// クリック判定(左ボタンの押下→ほぼ動かず離す)。orbit の左ドラッグと共存させるため、
			// 押している間の移動量がしきい値未満のときだけ「クリック」としてピックへ回す。
			float lastX{ 0.0f };
			float lastY{ 0.0f };
			bool leftPressed{ false };
			float dragDistance{ 0.0f };
			uint32_t panButtons{ 0 };	// UI レイアウトプレビュー: 押している中・右ボタン(bit)
			float rightPressX{ 0.0f };	// 右ボタンを押した位置(動かさずに離したら = 右クリック = メニュー)
			float rightPressY{ 0.0f };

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
				if (!forwardMouseToClient && (leftPressed || panButtons != 0) && owner != nullptr)
				{
					owner->HandleUiLayoutPointer(UiLayoutPointer::Move, x, y);
				}
				return clientListener != nullptr && forwardMouseToClient ? clientListener->OnMouseMove(window, x, y) : InputReply::Unhandled();
			}
			InputReply OnMouseButton(PlatformBaseWindow& window, MouseButton button, bool pressed, KeyModifier modifiers) override
			{
				if (!forwardMouseToClient && (button == MouseButton::Middle || button == MouseButton::Right))
				{
					// UI レイアウトプレビュー: 中・右ドラッグ = 表示のパン(1 つ目の押下で始め、全部離したら終える)。
					const uint32_t bit{ button == MouseButton::Middle ? 1u : 2u };
					const uint32_t before{ panButtons };
					if (button == MouseButton::Right)
					{
						if (pressed)
						{
							rightPressX = lastX;
							rightPressY = lastY;
						}
						else if ((panButtons & bit) != 0 && owner != nullptr
							&& std::abs(lastX - rightPressX) + std::abs(lastY - rightPressY) < 4.0f)
						{
							owner->HandleUiLayoutContextMenu(lastX, lastY); // パンせずに離した = 右クリック
						}
					}
					panButtons = pressed ? (panButtons | bit) : (panButtons & ~bit);
					if (owner != nullptr && (before == 0) != (panButtons == 0))
					{
						owner->HandleUiLayoutPointer(panButtons != 0 ? UiLayoutPointer::PanDown : UiLayoutPointer::PanUp, lastX, lastY);
					}
					return InputReply::Unhandled();
				}
				if (button == MouseButton::Left)
				{
					if (!forwardMouseToClient)
					{
						// UI レイアウトプレビュー: 押下で選択、押したままの移動でドラッグ移動(クリック判定は使わない)。
						if (pressed != leftPressed && owner != nullptr)
						{
							owner->HandleUiLayoutPointer(pressed ? UiLayoutPointer::Down : UiLayoutPointer::Up, lastX, lastY);
						}
						leftPressed = pressed;
						return InputReply::Unhandled();
					}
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
				return clientListener != nullptr && forwardMouseToClient ? clientListener->OnMouseButton(window, button, pressed, modifiers) : InputReply::Unhandled();
			}
			InputReply OnMouseWheel(PlatformBaseWindow& window, float deltaX, float deltaY) override
			{
				if (!forwardMouseToClient)
				{
					if (owner != nullptr && deltaY != 0.0f)
					{
						owner->HandleUiLayoutWheel(deltaY, lastX, lastY); // ホイール = カーソル位置を中心にズーム
					}
					return InputReply::Unhandled();
				}
				return clientListener != nullptr && forwardMouseToClient ? clientListener->OnMouseWheel(window, deltaX, deltaY) : InputReply::Unhandled();
			}
			InputReply OnKey(PlatformBaseWindow& window, Key key, bool pressed) override
			{
				if (!forwardMouseToClient && pressed && owner != nullptr && owner->HandleUiLayoutKey(key))
				{
					return InputReply::Unhandled();
				}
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
		PreviewMeshStats meshStats{};   // ImGui オーバーレイが読む(UpdateAndDraw が毎フレーム更新)
		bool meshStatsVisible{ false };
		std::unique_ptr<PreviewScene> scene{};
		std::unique_ptr<IViewportClient> client{};
		std::unique_ptr<StaticMeshPreviewController> meshController{};
		std::unique_ptr<PrefabPreviewController> prefabController{};
		std::unique_ptr<MaterialPreviewController> materialController{};
		std::unique_ptr<EffectPreviewController> effectController{};
		std::unique_ptr<AnimationPreviewController> animController{};
		std::unique_ptr<UiLayoutPreviewController> uiLayoutController{};
		ViewportId viewportId{ ViewportId::invalid() };
		// この view のポストプロセスの基底(固定露出)。ここが持ち主で、viewport(ViewportContext)と値を共有する。
		std::shared_ptr<PostProcessSnapshot> postProcessBase{ std::make_shared<PostProcessSnapshot>() };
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
		// ImGui オーバーレイのフック(生ポインタ this を渡してある)を必ず外す。
		// **窓はセッションより長生きする**(下記のとおり UiApplication が所有を続ける)ので、
		// 外し忘れると破棄済みセッションを指したまま毎フレーム呼ばれる。listener と同じ性質の罠。
		ClearImGuiOverlay();
		// 窓(shared_ptr)は UiApplication のウィンドウリストが所有を続け、UiApplication::Shutdown で死ぬ。
		// テクスチャ等の GPU 実体は rhi の遅延解放(フェンス完了待ち)に乗る。
	}

	void PreviewViewportSession::ClearImGuiOverlay()
	{
		if (_state == nullptr || _state->window == nullptr || UiApplication::GetInstance() == nullptr)
		{
			return;
		}
		if (UiRenderer* const uiRenderer{ UiApplication::GetInstance()->GetRenderer() })
		{
			uiRenderer->SetWindowImGuiDraw(*_state->window, nullptr, nullptr);
		}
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
		_state->effectController = std::make_unique<EffectPreviewController>(*_state->scene, _resources);
		_state->animController = std::make_unique<AnimationPreviewController>(*_state->scene, _resources);
		_state->uiLayoutController = std::make_unique<UiLayoutPreviewController>();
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
		// メッシュ統計オーバーレイは ImGui で描く(この窓専用のコンテキストへ)。
		// S2H の 8x8 1bit ミニフォントはシェーダ内デバッグ用で、アンチエイリアスも
		// サブピクセル位置も持たない。常設表示には ImGui のフォントを使う。
		if (UiRenderer* const uiRenderer{ UiApplication::GetInstance()->GetRenderer() })
		{
			uiRenderer->SetWindowImGuiDraw(*_state->window, &PreviewViewportSession::DrawImGuiOverlay, this);
		}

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
		(void)_renderSystem.GetOrCreateViewportPipeline(_state->viewportId.raw,
			RenderPipelineDesc{ .editorOverlays = true, .showGizmo = false, .enableSsr = false, .enableLocalExposure = false });
		(void)_renderSystem.GetOrCreateViewState(_state->viewportId.raw);
		// プレビューは固定露出(カメラ移動で明るさが揺れない)。
		{
			// 固定露出(Manual)。view の基底(Override 付き)= Volume が入っても基底として下に敷かれる。
			// 値はこのセッションが持ち、viewport へ関連付ける。描画へは毎フレームの入力(PostProcessFramePacket)として写しが渡る。
			_state->postProcessBase->Edit<ExposureParams>([](ExposureParams& exposure) { exposure.override_mode = true; exposure.mode = ExposureMode::Manual; });
			context->SetPostProcessBase(_state->postProcessBase);
		}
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
			HideUiLayout(); // プールに戻る窓に UI の面を残さない(次の持ち主が別の型でも映らない)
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

	ViewportId PreviewViewportSession::Viewport() const noexcept
	{
		return _state != nullptr ? _state->viewportId : ViewportId::invalid();
	}

	void PreviewViewportSession::ShowStaticMesh(const Guid& meshGuid, const uint64_t requestId)
	{
		EnsureState();
		HideUiLayout();
		_state->prefabController->Hide();
		_state->materialController->Hide();
		_state->effectController->Hide();
		_state->animController->Hide();
		_state->meshController->ShowMesh(meshGuid, requestId);
	}

	void PreviewViewportSession::ShowSkinnedMesh(const Guid& meshGuid, const uint64_t requestId)
	{
		EnsureState();
		HideUiLayout();
		_state->prefabController->Hide();
		_state->materialController->Hide();
		_state->effectController->Hide();
		_state->animController->Hide();
		_state->meshController->ShowSkinnedMesh(meshGuid, requestId);
	}

	void PreviewViewportSession::ShowPrefab(const Guid& prefabGuid, const uint64_t requestId)
	{
		EnsureState();
		HideUiLayout();
		_state->meshController->Hide();
		_state->materialController->Hide();
		_state->effectController->Hide();
		_state->animController->Hide();
		_state->prefabController->ShowPrefab(prefabGuid, requestId);
	}

	void PreviewViewportSession::ShowMaterial(const Guid& materialGuid, const uint64_t requestId)
	{
		EnsureState();
		HideUiLayout();
		_state->meshController->Hide();
		_state->prefabController->Hide();
		_state->animController->Hide();
		_state->effectController->Hide();
		_state->materialController->ShowMaterial(materialGuid, requestId);
	}

	void PreviewViewportSession::RequestScreenshot(const StringView fileName)
	{
		if (_state == nullptr || _state->window == nullptr || UiApplication::GetInstance() == nullptr)
		{
			return;
		}
		if (UiRenderer* const renderer{ UiApplication::GetInstance()->GetRenderer() })
		{
			renderer->RequestScreenshot(fileName, _state->window.get());
		}
	}

	void PreviewViewportSession::ShowEffect(const Guid& effectGuid, const uint64_t requestId)
	{
		EnsureState();
		HideUiLayout();
		_state->meshController->Hide();
		_state->prefabController->Hide();
		_state->materialController->Hide();
		_state->animController->Hide();
		_state->effectController->ShowEffect(effectGuid, requestId);
	}

	void PreviewViewportSession::SetEffectPreviewState(const EffectPreviewState& state)
	{
		EnsureState();
		_state->effectController->SetState(state);
	}

	bool PreviewViewportSession::ConsumeEffectSnapshot(EffectPreviewSnapshotInfo& outInfo)
	{
		return _state != nullptr && _state->effectController != nullptr && _state->effectController->ConsumeSnapshot(outInfo);
	}

	bool PreviewViewportSession::ConsumeEffectStats(EffectPreviewStatsInfo& outInfo)
	{
		return _state != nullptr && _state->effectController != nullptr && _state->effectController->ConsumeStats(outInfo);
	}

	void PreviewViewportSession::ShowSkeleton(const Guid& skeletonGuid, const uint64_t requestId)
	{
		EnsureState();
		HideUiLayout();
		_state->meshController->Hide();
		_state->prefabController->Hide();
		_state->materialController->Hide();
		_state->effectController->Hide();
		_state->animController->ShowSkeleton(skeletonGuid, requestId);
	}

	void PreviewViewportSession::ShowAnimClip(const Guid& skeletonGuid, const Guid& clipGuid,
		const Guid& skinnedMeshGuid, const uint64_t requestId)
	{
		EnsureState();
		HideUiLayout();
		_state->prefabController->Hide();
		_state->materialController->Hide();
		_state->effectController->Hide();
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

	bool PreviewViewportSession::ConsumeAnimTimeChanged(AnimPreviewTimeInfo& outInfo)
	{
		return _state != nullptr && _state->animController != nullptr
			&& _state->animController->ConsumeTimeChanged(outInfo);
	}

	bool PreviewViewportSession::ConsumeAnimJointPicked(uint64_t& outPathHash)
	{
		return _state != nullptr && _state->animController != nullptr
			&& _state->animController->ConsumePickedJoint(outPathHash);
	}

	void PreviewViewportSession::HandleUiLayoutPointer(const UiLayoutPointer kind, const float x, const float y)
	{
		if (_state == nullptr || _state->uiLayoutController == nullptr || !_state->uiLayoutController->IsShown())
		{
			return;
		}
		switch (kind)
		{
		case UiLayoutPointer::Down: _state->uiLayoutController->PointerDown(x, y); break;
		case UiLayoutPointer::Move: _state->uiLayoutController->PointerMove(x, y); break;
		case UiLayoutPointer::Up: _state->uiLayoutController->PointerUp(); break;
		case UiLayoutPointer::PanDown: _state->uiLayoutController->BeginPan(x, y); break;
		case UiLayoutPointer::PanUp: _state->uiLayoutController->EndPan(); break;
		}
	}

	void PreviewViewportSession::HandleUiLayoutContextMenu(const float x, const float y)
	{
		if (_state != nullptr && _state->uiLayoutController != nullptr && _state->uiLayoutController->IsShown())
		{
			_state->uiLayoutController->ContextRequest(x, y);
		}
	}

	void PreviewViewportSession::HandleUiLayoutWheel(const float steps, const float x, const float y)
	{
		if (_state != nullptr && _state->uiLayoutController != nullptr && _state->uiLayoutController->IsShown())
		{
			_state->uiLayoutController->Zoom(steps, x, y);
		}
	}

	bool PreviewViewportSession::HandleUiLayoutKey(const Key key)
	{
		if (_state == nullptr || _state->uiLayoutController == nullptr || !_state->uiLayoutController->IsShown())
		{
			return false;
		}
		switch (key)
		{
		case Key::F: _state->uiLayoutController->ResetView(); return true;
		case Key::Num1: _state->uiLayoutController->ZoomToActualSize(); return true;
		default: return false;
		}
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
				|| (_state->effectController != nullptr && _state->effectController->IsShowing(meshGuid))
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
		if (_state != nullptr && _state->effectController != nullptr)
		{
			_state->effectController->Refresh();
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
		const ResourceId id{ cubeGuid };
		_resources.RequestRoots(Span<const ResourceId>{ &id, 1 });
	}

	void PreviewViewportSession::DrawImGuiOverlay(ImGuiContext* const context, void* const user)
	{
		// **DLL 境界**: ImGui のカレントコンテキスト(GImGui)とアロケータ関数は、ImGui を静的
		// リンクしたモジュールごとのグローバルで、DLL を跨がない。Zen-Ui.dll が設定しても
		// この Zen-EditorRuntime.dll から見た GImGui は null のままで、ImGui::Begin で即
		// アクセス違反になる(実際にそれで落ちた)。呼ばれるたびにこの DLL の GImGui を束ね直す。
		if (context == nullptr)
		{
			return;
		}
		ImGui::SetCurrentContext(context);
		// アロケータもモジュールごと。未設定だと ImGui 既定の malloc で確保され、Ui 側の
		// Memory::Deallocate で解放されてヒープが壊れる。Ui と同じ Memory(Tag::Ui)へ向ける。
		static bool allocatorReady{ false };
		if (!allocatorReady)
		{
			allocatorReady = true;
			ImGui::SetAllocatorFunctions(
				[](size_t size, void*) -> void* {
					return Memory::Allocate(size, __STDCPP_DEFAULT_NEW_ALIGNMENT__, Memory::Tag::Ui);
				},
				[](void* pointer, void*) { Memory::Deallocate(pointer); },
				nullptr);
		}

		PreviewViewportSession* const self{ static_cast<PreviewViewportSession*>(user) };
		if (self != nullptr && self->_state != nullptr && self->_state->uiLayoutController != nullptr)
		{
			self->_state->uiLayoutController->DrawSelectionOverlay();
		}
		if (self == nullptr || self->_state == nullptr || !self->_state->meshStatsVisible)
		{
			return;
		}
		const PreviewMeshStats& stats{ self->_state->meshStats };
		// 背景付きの小さな固定パネル(移動/リサイズ/折り畳み不可・入力を取らない)。
		// 入力を取らないのは、この窓の ImGui へイベントを配線していないため
		// (UiRenderer::SetWindowImGuiDraw の注記を参照)。
		const ImGuiWindowFlags flags{ ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove
			| ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize
			| ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav
			| ImGuiWindowFlags_NoInputs };
		ImGui::SetNextWindowPos(ImVec2{ 8.0f, 8.0f }, ImGuiCond_Always);
		ImGui::SetNextWindowBgAlpha(0.55f);
		if (ImGui::Begin("PreviewMeshStats", nullptr, flags))
		{
			ImGui::Text("TRI %u", stats.triangleCount);
			ImGui::Text("VTX %u", stats.vertexCount);
			ImGui::Text("UV  %u", stats.uvChannelCount);
		}
		ImGui::End();
	}

	void PreviewViewportSession::UpdateAndDraw(const float deltaSeconds)
	{
		// per-window 経路の「普通の窓」なので、ここで item を出す以外に特別な描画はない。
		if (_state == nullptr || _state->window == nullptr || !_state->window->IsVisible())
		{
			return;
		}
		// UI レイアウトプレビューは 2D だけ: viewport を発行しない(= 3D パイプラインもシーン更新も回さない)。
		// 窓はクリア → UI の面(UiSystem が駆動)だけで描かれる。
		if (_state->uiLayoutController->IsShown())
		{
			_state->uiLayoutController->Update();
			if (UiRenderer* renderer{ UiApplication::GetInstance()->GetRenderer() })
			{
				renderer->SetViewportDrawItems(*_state->window, Span<const ViewportDrawItem>{});
			}
			return;
		}
		if (_state->client)
		{
			_state->client->Update(deltaSeconds);
		}
		_state->meshController->Update(_state->client.get());
		_state->prefabController->Update(_state->client.get());
		_state->materialController->Update(_state->client.get());
		_state->effectController->Update(_state->client.get(), deltaSeconds);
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
				_resources.TryGet<ResTextureCube>(ResourceId{ _state->pendingEnvironmentCube }) };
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
		// メッシュ統計オーバーレイ: 表示中 StaticMesh の TRI/VTX/UV を掴んでおく(描画は
		// DrawImGuiOverlay が ImGui フレーム内で行う)。GPU 印字(MeshStatsPass)は使わない。
		{
			PreviewMeshStats stats{};
			_state->meshStatsVisible = _state->meshController->TryGetMeshStats(stats);
			_state->meshStats = stats;
		}
		if (ViewportContext* context{ _viewports.get(_state->viewportId) })
		{
			context->Settings().showMeshStats = false; // S2H 印字は無効(ImGui へ移行済み)
		}

		// 変更検出の flush: プレビュー World は EngineLoop(editor/game)の flush 経路の外にいるため、
		// セッションが自分で消費する。コントローラ更新(セッター/解決マーク)より後・描画発行より前。
		// 破棄 flush〜スキンフレーム確定までがこの World の同期点(RenderSceneWriteGate)。
		const RenderSceneSyncWindowScope syncWindow{};
		_state->scene->GetWorld().FlushPendingDestroys(); // 遅延破棄の同期点(描画反映の直前。DeferredDestroy.md)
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

	void PreviewViewportSession::ShowUiLayout()
	{
		EnsureState();
		_state->meshController->Hide();
		_state->prefabController->Hide();
		_state->materialController->Hide();
		_state->effectController->Hide();
		_state->animController->Hide();
		if (_state->window != nullptr)
		{
			_state->uiLayoutController->Show(_state->window);
		}
		_state->adapter.forwardMouseToClient = false;
	}

	void PreviewViewportSession::HideUiLayout()
	{
		if (_state == nullptr || _state->uiLayoutController == nullptr)
		{
			return;
		}
		_state->uiLayoutController->Hide();
		_state->adapter.forwardMouseToClient = true;
	}

	void PreviewViewportSession::SetUiLayoutPreviewState(const StringView markup, const StringView selectedPath,
		const int32_t designWidth, const int32_t designHeight)
	{
		EnsureState();
		_state->uiLayoutController->SetState(markup, selectedPath, designWidth, designHeight);
	}

	bool PreviewViewportSession::ConsumeUiLayoutEvent(UiLayoutPreviewEvent& outEvent)
	{
		return _state != nullptr && _state->uiLayoutController != nullptr
			&& _state->uiLayoutController->ConsumeEvent(outEvent);
	}

	void PreviewViewportSession::DetachInput()
	{
		// listener(生ポインタ)を UiApplication 破棄前に外す(以後の通知防止。アダプタ本体はセッションと一緒に死ぬ)。
		if (_state != nullptr && _state->window != nullptr && _state->window->GetPlatformWindow() != nullptr)
		{
			_state->window->GetPlatformWindow()->SetEventListener(nullptr);
		}
		ClearImGuiOverlay(); // ImGui フックも同じ理由で外す(生ポインタ this を渡してある)
	}
}
