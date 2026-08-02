#include <ZnEditorRuntime/PreviewViewportSession.h>
#include <ZnEditorRuntime/EditorViewportClient.h> // CreateEditorViewportClient(具象 orbit)

#include "StaticMeshPreviewController.h"
#include "PrefabPreviewController.h"
#include "MaterialPreviewController.h"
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
			bool closeRequested{ false };                    // 所有者(subsystem)が Tick 冒頭で消費

			void OnWindowResized(PlatformBaseWindow& window, uint32_t newWidth, uint32_t newHeight) override
			{
				if (renderer != nullptr)
				{
					renderer->OnWindowResized(window, newWidth, newHeight);
				}
			}
			InputReply OnMouseMove(PlatformBaseWindow& window, float x, float y) override
			{
				return clientListener != nullptr ? clientListener->OnMouseMove(window, x, y) : InputReply::Unhandled();
			}
			InputReply OnMouseButton(PlatformBaseWindow& window, MouseButton button, bool pressed, KeyModifier modifiers) override
			{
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
		ViewportId viewportId{ ViewportId::invalid() };
		InputAdapter adapter{};
		bool environmentEnabled{ true };
		bool collisionVisible{ false }; // 内包コリジョンのワイヤ表示(preview.collision)
		// cooked TextureCube 環境(ファイル直読みより優先)。pending はロード完了までポーリング。
		Guid pendingEnvironmentCube{};
		uint32_t environmentCubeSrv{ rhi::InvalidBindlessIndex };
		uint32_t environmentRetryCountdown{ 0 };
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
		// プレビューは固定露出(カメラ移動で明るさが揺れない。UE のアセットビューアと同じ方針)。
		context->Settings().exposure = ExposureSettings{ ExposureMode::Manual, 0.0f };

		_state->client = CreateEditorViewportClient(); // orbit(具象は同モジュール=factory 注入は不要)
		_state->client->SetViewport(_state->viewportId);
		context->SetCamera(&_state->client->Camera());
		_state->adapter.clientListener = _state->client->InputListener();
		_state->adapter.renderer = UiApplication::GetInstance()->GetRenderer();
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
		_state->meshController->ShowMesh(meshGuid, requestId);
	}

	void PreviewViewportSession::ShowPrefab(const Guid& prefabGuid, const uint64_t requestId)
	{
		EnsureState();
		_state->meshController->Hide();
		_state->materialController->Hide();
		_state->prefabController->ShowPrefab(prefabGuid, requestId);
	}

	void PreviewViewportSession::ShowMaterial(const Guid& materialGuid, const uint64_t requestId)
	{
		EnsureState();
		_state->meshController->Hide();
		_state->prefabController->Hide();
		_state->materialController->ShowMaterial(materialGuid, requestId);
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

	void PreviewViewportSession::SetCollisionVisible(const bool visible)
	{
		if (_state != nullptr)
		{
			_state->collisionVisible = visible;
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
		return _state != nullptr
			&& ((_state->meshController != nullptr && _state->meshController->IsShowing(meshGuid))
				|| (_state->prefabController != nullptr && _state->prefabController->IsShowing(meshGuid))
				|| (_state->materialController != nullptr && _state->materialController->IsShowing(meshGuid)));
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
	}

	bool PreviewViewportSession::HasEnvironmentMap() const
	{
		return _state != nullptr && _state->environmentCubeSrv != rhi::InvalidBindlessIndex;
	}

	void PreviewViewportSession::ShowEnvironmentCube(const Guid& cubeGuid)
	{
		EnsureState();
		_state->pendingEnvironmentCube = cubeGuid;
		_state->environmentRetryCountdown = 0;
		const AssetId id{ cubeGuid };
		_resources.Prefetch(Span<const AssetId>{ &id, 1 });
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
			else if (++_state->environmentRetryCountdown >= 30)
			{
				// パス登録が後着する経路(エディタの非同期 cook)。Prefetch は冪等なので周期リトライ。
				_state->environmentRetryCountdown = 0;
				const AssetId id{ _state->pendingEnvironmentCube };
				_resources.Prefetch(Span<const AssetId>{ &id, 1 });
			}
		}
		// 変更検出の flush: プレビュー World は EngineLoop(editor/game)の flush 経路の外にいるため、
		// セッションが自分で消費する。コントローラ更新(セッター/解決マーク)より後・描画発行より前。
		_state->scene->RenderAttachment().Binding().FlushChangedEntities();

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
