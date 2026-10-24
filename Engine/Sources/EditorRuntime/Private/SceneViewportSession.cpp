#include <ZnEditorRuntime/SceneViewportSession.h>
#include <ZnEditorRuntime/EditorViewportClient.h> // CreateEditorViewportClient(具象フライ/オービット)

#include <ZnEngine/IViewportClient.h>
#include <ZnEngine/ViewportClientList.h>
#include <ZnEngine/ViewportDrawItem.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/RenderSystem.h>

#include <ZnUi/UiApplication.h>    // UiApplication / WindowCreateInfo
#include <ZnCore/Misc/CommandLine.h> // --embedded(offscreen 生成でフラッシュ防止)
#include <ZnUi/UiRenderer.h>
#include <ZnUi/Widgets/UiWindow.h> // make_shared に完全型が要る
#include <ZnAppCore/Window.h>      // PlatformBaseWindow::GetClientSize / GetWindowHandle
#include <ZnAppCore/PlatformBase/InputReply.h>
#include <ZnAppCore/PlatformBase/InputTypes.h>
#include <ZnAppCore/PlatformBase/WindowEventListener.h>

#include <ZnCore/Containers/Span.h>
#include <ZnCore/Logging/Log.h>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogSceneViewport, Info, All);
	}

	/**
	* セッションの実体。入力は窓イベント直結アダプタ: client(フライ/オービット+ピック/ギズモ)へ
	* 全転送し、リサイズは swapchain 追従、ボタン押下でフォーカスを ViewportClientList へ通知する
	* (ギズモの担当 view ゲート=EngineLoop が Focus を毎フレーム読む)。
	*/
	struct SceneViewportSession::State final
	{
		struct InputAdapter final : IWindowEventListener
		{
			IWindowEventListener* clientListener{ nullptr }; // ペイン client の listener(非所有)
			UiRenderer* renderer{ nullptr };                 // swapchain リサイズ追従(非所有)
			ViewportClientList* clients{ nullptr };          // フォーカス通知先(非所有)
			ViewportId viewportId{ ViewportId::invalid() };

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
				// どのボタンでも押下=このペインがフォーカス(ギズモ/キー配送の担当 view が切り替わる)。
				if (pressed && clients != nullptr && !(viewportId == ViewportId::invalid()))
				{
					clients->SetFocus(viewportId);
				}
				return clientListener != nullptr
					? clientListener->OnMouseButton(window, button, pressed, modifiers) : InputReply::Unhandled();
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
				if (focused && clients != nullptr && !(viewportId == ViewportId::invalid()))
				{
					clients->SetFocus(viewportId);
				}
				if (clientListener != nullptr)
				{
					clientListener->OnFocusChanged(window, focused);
				}
			}
			bool OnCloseRequested(PlatformBaseWindow&) override
			{
				// 埋め込みペインに X は無い(閉じる権威はエディタ=CloseSceneViewportMsg)。要求は無視する。
				return true;
			}
		};

		std::shared_ptr<UiWindow> window{};
		std::unique_ptr<IViewportClient> client{};
		ViewportId viewportId{ ViewportId::invalid() };
		InputAdapter adapter{};
		bool clientRegistered{ false }; // ViewportClientList へ登録中(表示中のみ true)
	};

	SceneViewportSession::SceneViewportSession(RenderSystem& renderSystem,
		ViewportContextRegistry& viewports, ViewportClientList& clients)
		: _renderSystem{ renderSystem }
		, _viewports{ viewports }
		, _clients{ clients }
	{
	}

	SceneViewportSession::~SceneViewportSession()
	{
		if (_state != nullptr)
		{
			if (_state->clientRegistered)
			{
				_clients.Remove(_state->client.get());
			}
			if (_state->viewportId != ViewportId::invalid())
			{
				_viewports.erase(_state->viewportId); // 破棄済み client を指す context を残さない
				_renderSystem.DestroyViewportPipeline(_state->viewportId.raw);
				_renderSystem.DestroyViewState(_state->viewportId.raw); // 履歴 GPU 実体は遅延解放に乗る
			}
		}
		// 窓(shared_ptr)は UiApplication のウィンドウリストが所有を続け、UiApplication::Shutdown で死ぬ。
	}

	void SceneViewportSession::EnsureWindowOpen()
	{
		if (_state != nullptr && _state->window != nullptr)
		{
			_state->window->Show(); // 再表示(CreateViewport は冪等=swapchain を再生成しない)
			if (!_state->clientRegistered)
			{
				_clients.Add(_state->client.get()); // 休眠解除(Update/ピック消費の対象へ戻す)
				_state->clientRegistered = true;
			}
			return;
		}
		_state = std::make_unique<State>();

		_state->window = std::make_shared<UiWindow>();
		_state->window->SetSwapChainWaitable(false); // ペーシングゲートはメイン窓の 1 本
		WindowCreateInfo createInfo{};
		createInfo.width = 640;
		createInfo.height = 360;
		createInfo.title = u8"Zen Scene View";
		// メイン窓と同じく、エディタ埋め込み時は画面外に生成して SetParent 前のフラッシュを防ぐ。
		createInfo.offscreen = CommandLine::Get().HasOption(u8"embedded");
		UiApplication::GetInstance()->AddWindow(_state->window, createInfo);

		_state->viewportId = _viewports.emplace();
		ViewportContext* context{ _viewports.get(_state->viewportId) };
		context->SetId(_state->viewportId);
		// シーンは所有しない(UpdateAndDraw が毎フレーム Active World のシーンを張る)。
		// パイプラインはメインと同構成(editorOverlays+ギズモ。ギズモは ActiveViewId ゲートで
		// フォーカスペインだけが描く)。
		(void)_renderSystem.GetOrCreateViewportPipeline(_state->viewportId.raw, RenderPipelineDesc{});
		(void)_renderSystem.GetOrCreateViewState(_state->viewportId.raw);
		// ペインの既定: 開発アイコンは出さない(シーン編集の従ビュー)。エディタが Ready 後に全量を送る。
		context->Settings().showEditorIcons = false;

		_state->client = CreateEditorViewportClient();
		_state->client->SetViewport(_state->viewportId);
		context->SetCamera(&_state->client->Camera());
		// 視点はメインビューポート(ViewportClientList の先頭 client)の現在姿勢から開始。
		if (_clients.Clients().size() > 0)
		{
			Vector3f position{};
			float yaw{ 0.0f };
			float pitch{ 0.0f };
			float fov{ 0.0f };
			if (_clients.Clients()[0]->GetCameraPose(position, yaw, pitch, fov))
			{
				_state->client->SetCameraPose(position, yaw, pitch, fov);
			}
		}
		_clients.Add(_state->client.get());
		_state->clientRegistered = true;

		_state->adapter.clientListener = _state->client->InputListener();
		_state->adapter.renderer = UiApplication::GetInstance()->GetRenderer();
		_state->adapter.clients = &_clients;
		_state->adapter.viewportId = _state->viewportId;
		// 入力は共有 InputRouter を迂回して直結(teardown は SetEventListener(nullptr) が先=生ポインタ契約)。
		_state->window->GetPlatformWindow()->SetEventListener(&_state->adapter);
		ZEN_LOG(LogSceneViewport, Info, u8"シーンペイン窓を生成しました(viewport={Id})",
			_state->viewportId.raw);
	}

	void SceneViewportSession::Hide()
	{
		if (_state == nullptr)
		{
			return;
		}
		if (_state->window != nullptr)
		{
			_state->window->Hide(); // 非可視=UiApplication の描画ループから外れる(Present しない)
		}
		// シーンの結び付けも外す(再表示すれば UpdateAndDraw が毎フレーム張り直す)。残すと、隠れたペインの
		// ショーフラグが「この world を描くビュー」の和に数えられ、コンポーネント可視化の枝刈りが効かない
		// (例: コリジョン ON のペインを閉じても全コライダーの線を積み続ける)。
		if (ViewportContext* context{ _viewports.get(_state->viewportId) })
		{
			context->SetScene(nullptr);
		}
		if (_state->clientRegistered)
		{
			// 休眠: Update/ピック消費/フォーカスの対象から外す(フォーカスはメインへ戻る)。
			_clients.Remove(_state->client.get());
			_state->clientRegistered = false;
		}
	}

	ViewportId SceneViewportSession::Viewport() const noexcept
	{
		return _state != nullptr ? _state->viewportId : ViewportId::invalid();
	}

	uint64_t SceneViewportSession::WindowHandle() const
	{
		if (_state == nullptr || _state->window == nullptr)
		{
			return 0;
		}
		return reinterpret_cast<uint64_t>(_state->window->GetPlatformWindow()->GetWindowHandle());
	}

	void SceneViewportSession::ApplySettings(const ViewMode viewMode, const ShowFlags showFlags,
		const bool showGrid, const bool showEditorIcons, const bool showViewAxes, const uint8_t axisView)
	{
		if (_state == nullptr || _state->viewportId == ViewportId::invalid())
		{
			return;
		}
		if (ViewportContext* context{ _viewports.get(_state->viewportId) })
		{
			RenderViewSettings& settings{ context->Settings() };
			settings.viewMode = viewMode;
			settings.showFlags = showFlags;
			settings.showGrid = showGrid;
			settings.showEditorIcons = showEditorIcons;
			settings.showViewAxes = showViewAxes;
		}
		// 軸固定ビュー(0=自由透視、1..6=Top/Bottom/Front/Back/Left/Right)。カメラの配置・投影・
		// 操作制限(回転無効)は client が一括で行う。
		if (_state->client != nullptr)
		{
			_state->client->SetAxisView(axisView);
		}
	}

	void SceneViewportSession::UpdateAndDraw(RenderScene* activeScene)
	{
		// per-window 経路の「普通の窓」— シーン追従+全面 1 item の発行だけ(client の Update は
		// ViewportClientList 登録経由で EngineLoop が回す)。
		if (_state == nullptr || _state->window == nullptr || !_state->window->IsVisible())
		{
			return;
		}
		if (ViewportContext* context{ _viewports.get(_state->viewportId) })
		{
			context->SetScene(activeScene); // play ⇄ 編集の切替に毎フレーム追従(メインと同じ)
		}
		uint32_t paneWidth{ 0 };
		uint32_t paneHeight{ 0 };
		_state->window->GetPlatformWindow()->GetClientSize(paneWidth, paneHeight);
		if (paneWidth > 0 && paneHeight > 0)
		{
			const ViewportDrawItem paneItem{ _state->viewportId, 0, 0, paneWidth, paneHeight };
			if (UiRenderer* renderer{ UiApplication::GetInstance()->GetRenderer() })
			{
				renderer->SetViewportDrawItems(*_state->window, Span<const ViewportDrawItem>{ &paneItem, 1 });
			}
		}
	}

	void SceneViewportSession::DetachInput()
	{
		// listener(生ポインタ)を UiApplication 破棄前に外す(以後の通知防止。アダプタ本体はセッションと一緒に死ぬ)。
		if (_state != nullptr && _state->window != nullptr && _state->window->GetPlatformWindow() != nullptr)
		{
			_state->window->GetPlatformWindow()->SetEventListener(nullptr);
		}
	}
}
