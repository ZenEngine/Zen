#include "MeshPreviewHost.h"
#include "PreviewScene.h"
#include <ZnCore/Console/Console.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Strings/String.h>   // String / AsChar
#include <ZnCore/Containers/Span.h>
#include <ZnUi/UiApplication.h>       // UiApplication / WindowCreateInfo
#include <ZnUi/UiRenderer.h>          // UiRenderer
#include <ZnUi/Widgets/UiWindow.h>    // UiWindow(make_shared に完全型が要る)
#include <ZnEngine/ViewportDrawItem.h>
#include <ZnAppCore/Window.h>         // PlatformBaseWindow::GetClientSize / GetWindowHandle
#include <ZnAppCore/PlatformBase/WindowEventListener.h>
#include <ZnEngine/IViewportClient.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <charconv>
#include <vector>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogMeshPreview, Info, All);

		// アセットプレビュー窓の要求受け(コンソール/エディタ IPC 共通の受信箱)。適用は毎 Tick 冒頭の
		// ProcessRequests(コンソールは SceneSync のポンプ中や ImGui 構築中=描画中に実行されるため、その場で
		// 窓の生成/破棄をしない。camera.set と同じ pending パターン)。プロセス単一の窓なので file-scope でよい。
		bool g_previewOpenRequested{ false };
		bool g_previewCloseRequested{ false };
		bool g_previewMeshRequested{ false };
		Guid g_previewMeshGuid{};
		uint64_t g_previewRequestCounter{ 0 };
		// エディタの型付き要求(RequestOpen)由来の文脈。sessionId は Ready のエコー用、
		// requestId はエディタ採番の単調増加(最新以外のロード完了を破棄する鍵)。
		uint64_t g_previewSessionId{ 0 };
		bool g_previewReadySendPending{ false };
		uint64_t g_previewExternalRequestId{ 0 };
		bool g_previewHasExternalRequestId{ false };
		String g_previewMeshFilePath{};                // preview.meshfile の保留パス(空=要求なし)
		std::vector<String> g_pendingRegisterFiles{};  // asset.registerfile の保留パス(同一フレーム複数可)

		[[nodiscard]] bool ParseHexU64(StringView text, uint64_t& outValue)
		{
			const char* first{ AsChar(text.data()) };
			const auto result{ std::from_chars(first, first + text.size(), outValue, 16) };
			return result.ec == std::errc{};
		}

		zen::ConsoleCommand g_cmdPreviewOpen{
			u8"preview.open",
			u8"アセットプレビュー窓を開く(スタンドアロンデバッグ用。エディタは型付き要求を使う)",
			[](Span<const StringView>) { g_previewOpenRequested = true; }
		};

		zen::ConsoleCommand g_cmdPreviewClose{
			u8"preview.close",
			u8"アセットプレビュー窓を閉じる(非表示。窓/スワップチェーンは保持)",
			[](Span<const StringView>) { g_previewCloseRequested = true; }
		};

		zen::ConsoleCommand g_cmdAssetRegisterFile{
			u8"asset.registerfile",
			u8"アセットファイルをヘッダ Guid でパス登録する(スタンドアロンデバッグ用。表示はしない。"
			u8"パスは空白なしの絶対パス)。 asset.registerfile <absolute-path>",
			[](Span<const StringView> args)
			{
				if (args.size() < 1)
				{
					ZEN_LOG(LogMeshPreview, Warning, u8"[asset.registerfile] 引数不足。 asset.registerfile <absolute-path>");
					return;
				}
				g_pendingRegisterFiles.emplace_back(args[0]);
			}
		};

		zen::ConsoleCommand g_cmdPreviewMeshFile{
			u8"preview.meshfile",
			u8"cooked StaticMesh(.znasset)を直接プレビュー表示する(スタンドアロンデバッグ用。"
			u8"パスは空白なしの絶対パス)。 preview.meshfile <absolute-path>",
			[](Span<const StringView> args)
			{
				if (args.size() < 1)
				{
					ZEN_LOG(LogMeshPreview, Warning, u8"[preview.meshfile] 引数不足。 preview.meshfile <absolute-path>");
					return;
				}
				g_previewMeshFilePath = String{ args[0] };
				g_previewOpenRequested = true;
			}
		};

		zen::ConsoleCommand g_cmdPreviewMesh{
			u8"preview.mesh",
			u8"StaticMesh をプレビュー表示する。 preview.mesh <guidLow-hex> <guidHigh-hex>",
			[](Span<const StringView> args)
			{
				uint64_t low{ 0 };
				uint64_t high{ 0 };
				if (args.size() < 2 || !ParseHexU64(args[0], low) || !ParseHexU64(args[1], high))
				{
					ZEN_LOG(LogMeshPreview, Warning, u8"[preview.mesh] 引数不足。 preview.mesh <guidLow-hex> <guidHigh-hex>");
					return;
				}
				g_previewMeshGuid = Guid{ low, high };
				g_previewMeshRequested = true;
				g_previewOpenRequested = true;
			}
		};
	}

	/**
	* アセットプレビュー窓の実体(第 2 OS ウィンドウ)。描画は UiRenderer の per-window 経路に
	* 「全面 1 item を発行する普通の窓」として乗る(窓ごとの特例パスを作らない)。入力は共有
	* InputRouter を迂回して orbit client へ直結(全面 1 viewport=hit-test 不要)。クローズ要求(×)は
	* 所有者(本ホスト)が受けて Hide=可視状態と描画/Present 停止が同期する。
	*/
	struct MeshPreviewHost::Window final
	{
		/** 第 2 窓のイベント直結アダプタ(orbit client+リサイズの swapchain 追従+クローズ要求)。 */
		struct InputAdapter final : IWindowEventListener
		{
			IWindowEventListener* clientListener{ nullptr }; // orbit client の listener(非所有)
			UiRenderer* renderer{ nullptr };                 // swapchain リサイズ追従(非所有)
			bool closeRequested{ false };                    // 所有者が Tick 冒頭で消費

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
			InputReply OnMouseButton(PlatformBaseWindow& window, MouseButton button, bool pressed) override
			{
				return clientListener != nullptr ? clientListener->OnMouseButton(window, button, pressed) : InputReply::Unhandled();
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
		ViewportId viewportId{ ViewportId::invalid() };
		InputAdapter adapter{};
	};

	MeshPreviewHost::MeshPreviewHost(RenderSystem& renderSystem, ResourceManager& resources, ViewportContextRegistry& viewports)
		: _renderSystem(renderSystem)
		, _resources(resources)
		, _viewports(viewports)
	{
	}

	MeshPreviewHost::~MeshPreviewHost() = default;

	void MeshPreviewHost::SetClientFactory(std::function<std::unique_ptr<IViewportClient>()> factory)
	{
		_clientFactory = std::move(factory);
	}

	void MeshPreviewHost::SetReadyCallback(std::function<void(uint64_t, uint64_t)> callback)
	{
		_readyCallback = std::move(callback);
	}

	void MeshPreviewHost::RequestOpen(const Guid& meshGuid, const uint64_t requestId, const uint64_t sessionId)
	{
		g_previewOpenRequested = true;
		g_previewSessionId = sessionId;
		g_previewReadySendPending = true;
		if (meshGuid.IsValid())
		{
			g_previewMeshGuid = meshGuid;
			g_previewMeshRequested = true;
			g_previewExternalRequestId = requestId;
			g_previewHasExternalRequestId = true;
		}
	}

	void MeshPreviewHost::RequestClose()
	{
		g_previewCloseRequested = true;
	}

	void MeshPreviewHost::EnsureWindow()
	{
		if (_window != nullptr)
		{
			_window->window->Show(); // 再表示(CreateViewport は冪等=swapchain を再生成しない)
			return;
		}

		_window = std::make_unique<Window>();
		_window->window = std::make_shared<UiWindow>();
		_window->window->SetSwapChainWaitable(false); // ペーシングゲートはメイン窓の 1 本
		WindowCreateInfo createInfo{};
		createInfo.width = 960;
		createInfo.height = 540;
		createInfo.title = u8"Zen Mesh Preview";
		UiApplication::GetInstance()->AddWindow(_window->window, createInfo);

		_window->scene = std::make_unique<PreviewScene>(_renderSystem, _resources);
		_window->viewportId = _viewports.emplace();
		ViewportContext* context{ _viewports.get(_window->viewportId) };
		context->SetId(_window->viewportId);
		context->SetScene(&_window->scene->Scene());
		if (_clientFactory)
		{
			_window->client = _clientFactory();
		}
		if (_window->client)
		{
			_window->client->SetViewport(_window->viewportId);
			context->SetCamera(&_window->client->Camera());
			_window->adapter.clientListener = _window->client->InputListener();
		}
		_window->adapter.renderer = UiApplication::GetInstance()->GetRenderer();
		// 入力は共有 InputRouter を迂回して直結(teardown は SetEventListener(nullptr) が先=生ポインタ契約)。
		_window->window->GetPlatformWindow()->SetEventListener(&_window->adapter);
		ZEN_LOG(LogMeshPreview, Info, u8"アセットプレビュー窓を生成しました(viewport={Id})",
			_window->viewportId.raw);
	}

	void MeshPreviewHost::ProcessRequests()
	{
		// asset.registerfile の保留分(スタンドアロンデバッグ: 依存アセットの事前登録)。
		if (!g_pendingRegisterFiles.empty())
		{
			for (const String& path : g_pendingRegisterFiles)
			{
				const AssetId registered{ _resources.RegisterAssetFile(path.c_str()) };
				if (!registered.IsValid())
				{
					ZEN_LOG(LogMeshPreview, Warning, u8"[asset.registerfile] 登録に失敗しました(非 ZNAS/読めない): {Path}",
						path.GetData());
				}
			}
			g_pendingRegisterFiles.clear();
		}

		// ×ボタン(WM_CLOSE)→ クローズ手順(可視状態と描画停止を同期させる)。
		if (_window != nullptr && _window->adapter.closeRequested)
		{
			_window->adapter.closeRequested = false;
			g_previewCloseRequested = true;
		}
		if (g_previewCloseRequested)
		{
			g_previewCloseRequested = false;
			if (_window != nullptr)
			{
				_window->window->Hide(); // 非可視=UiApplication の描画ループから外れる(Present しない)
			}
		}
		if (g_previewOpenRequested || g_previewMeshRequested)
		{
			g_previewOpenRequested = false;
			EnsureWindow();
			// パス直指定(スタンドアロンデバッグ): 登録の裏口 RegisterAssetFile で Guid 化してから同じ経路へ。
			if (!g_previewMeshFilePath.IsEmpty() && _window != nullptr)
			{
				const AssetId registered{ _resources.RegisterAssetFile(g_previewMeshFilePath.c_str()) };
				g_previewMeshFilePath = String{};
				if (registered.IsValid())
				{
					g_previewMeshGuid = registered.value;
					g_previewMeshRequested = true;
				}
				else
				{
					ZEN_LOG(LogMeshPreview, Warning, u8"[preview.meshfile] 登録に失敗しました(非 ZNAS/読めない)");
				}
			}
			if (g_previewMeshRequested && _window != nullptr)
			{
				g_previewMeshRequested = false;
				const uint64_t requestId{ g_previewHasExternalRequestId
					? g_previewExternalRequestId
					: ++g_previewRequestCounter };
				g_previewHasExternalRequestId = false;
				_window->scene->SetStaticMesh(g_previewMeshGuid, requestId);
			}
			// エディタへの準備完了通知(窓生成/再表示のたび=エディタが再埋め込みできる)。
			if (g_previewReadySendPending && _window != nullptr && _readyCallback)
			{
				g_previewReadySendPending = false;
				const uint64_t hwnd{ reinterpret_cast<uint64_t>(
					_window->window->GetPlatformWindow()->GetWindowHandle()) };
				_readyCallback(g_previewSessionId, hwnd);
			}
		}
	}

	void MeshPreviewHost::UpdateAndDraw(const float deltaSeconds)
	{
		// per-window 経路の「普通の窓」なので、ここで item を出す以外に特別な描画はない。
		if (!_window || !_window->window->IsVisible())
		{
			return;
		}
		if (_window->client)
		{
			_window->client->Update(deltaSeconds);
		}
		_window->scene->Update(_window->client.get());
		uint32_t previewWidth{ 0 };
		uint32_t previewHeight{ 0 };
		_window->window->GetPlatformWindow()->GetClientSize(previewWidth, previewHeight);
		if (previewWidth > 0 && previewHeight > 0)
		{
			const ViewportDrawItem previewItem{ _window->viewportId, 0, 0, previewWidth, previewHeight };
			if (UiRenderer* renderer{ UiApplication::GetInstance()->GetRenderer() })
			{
				renderer->SetViewportDrawItems(
					*_window->window, Span<const ViewportDrawItem>{ &previewItem, 1 });
			}
		}
	}

	void MeshPreviewHost::EndFrame()
	{
		if (_window)
		{
			_window->scene->EndFrame(); // プレビュー World の retire も毎フレーム前進(非表示中も安全)
		}
	}

	void MeshPreviewHost::DetachInput()
	{
		// listener(生ポインタ)を UiApplication 破棄前に外す(以後の通知防止。アダプタ本体は窓と一緒に死ぬ)。
		if (_window && _window->window && _window->window->GetPlatformWindow())
		{
			_window->window->GetPlatformWindow()->SetEventListener(nullptr);
		}
	}
}
