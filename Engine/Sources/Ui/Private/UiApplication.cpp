#include <ZnAppCore/Windows/WindowsApplication.h>
#include <ZnAppCore/PlatformBase/InputTypes.h>
#include <ZnUi/UiApplication.h>
#include <ZnUi/Widgets/UiWindow.h>
#include <ZnUi/UiRenderer.h>
#include <ZnUi/ImGuiInputBackend.h>
#include <ZnAppCore/Window.h>
#include <ZnAppCore/Application.h>
#include <ZnAppCore/Input/InputRouter.h>
#include <ZnAppCore/PlatformBase/PlatformBaseWindow.h>
#include <chrono>
#include <cstdint>
#include <thread>
#include <utility>

#include <ZnRenderer/RenderSceneWriteGate.h> // 窓の追加 = 寿命操作(バリア)
namespace zen
{
	std::shared_ptr<UiApplication> UiApplication::_instance = nullptr;


	void UiApplication::Initialize(const std::shared_ptr<UiRenderer>& renderer)
	{
		UiApplication::Create(std::move(PlatformApplication::CreateApplication()));
		_instance->_renderer = renderer;

		// 入力層を構成する。window の listener は InputRouter にし、未消費イベントを
		// ImGui入力バックエンド → レンダラ(リサイズ)の順でファンアウトする。
		_instance->_imguiInput = std::make_unique<ImGuiInputBackend>();
		_instance->_inputRouter = std::make_unique<InputRouter>();
		_instance->_inputRouter->AddListener(_instance->_imguiInput.get());
		_instance->_inputRouter->AddListener(renderer.get());

		// 既定キーバインド: @(JIS)/`(US) = Esc下の物理キー(VK_OEM_3 → GraveAccent)でコンソール開閉。
		_instance->_inputRouter->Shortcuts().Bind(
			InputChord{ Key::GraveAccent, KeyModifier::None }, u8"console.toggle");
#if !ZEN_BUILD_RETAIL
		// F9 = スクリーンショット(開発機能)。全体ショートカットなので編集/Play/スタンドアロンのどれでも効く。
		_instance->_inputRouter->Shortcuts().Bind(
			InputChord{ Key::F9, KeyModifier::None }, u8"TakeScreenShot");
		// Pause = デバッグ用の一時停止/解除(Docs/Design/PlayPause.md §10)。Play 中だけ効く(edit 中は無視される)。
		_instance->_inputRouter->Shortcuts().Bind(
			InputChord{ Key::Pause, KeyModifier::None }, u8"play.togglepause");
		_instance->_inputRouter->Shortcuts().Bind(
			InputChord{ Key::F10, KeyModifier::None }, u8"play.step");
#endif
	}

	void UiApplication::Shutdown()
	{
		_instance.reset();
	}

	void UiApplication::Tick()
	{
		// 段は 3 つ: OS メッセージ → UI(ImGui)の構築 = ゲーム側の処理 → 描画。sim と描画を重ねるモード(EngineLoop)は、
		// この 3 つを別々に呼ぶ(描画だけを描画の連鎖のスレッドで走らせる)。
		if (!PumpMessages())
		{
			return;
		}
		BuildWindowUi();
		DrawWindows();
	}

	bool UiApplication::PumpMessages()
	{
		_platformApp->PumpMessages();
		return !_platformApp->IsExitRequested();
	}

	void UiApplication::BuildWindowUi()
	{
		for (const std::shared_ptr<UiWindow>& window : _windows)
		{
			const PlatformBaseWindow* platform{ window->GetPlatformWindow() };
			if (window->IsVisible() && (platform == nullptr || platform->IsVisibleOnScreen()))
			{
				_renderer->BuildWindowUi(window.get());
			}
		}
	}

	bool UiApplication::IsExitRequested() const
	{
		return _platformApp->IsExitRequested();
	}

	PlatformBaseWindow* UiApplication::GetMainPlatformWindow() const noexcept
	{
		return _windows.empty() ? nullptr : _windows.front()->GetPlatformWindow();
	}

	void UiApplication::AddInputListener(IWindowEventListener* listener)
	{
		if (_inputRouter && listener)
		{
			_inputRouter->AddListener(listener);
		}
	}

	void UiApplication::AddWindow(std::shared_ptr<UiWindow> window)
	{
		AddWindow(std::move(window), WindowCreateInfo{});
	}

	void UiApplication::AddWindow(std::shared_ptr<UiWindow> window, const WindowCreateInfo& createInfo)
	{
		// 窓の一覧は描画の連鎖(DrawWindows)が読む = 追加は寿命操作(描画の連鎖が終わってから)。
		const RenderSceneBarrierScope barrier{};
		_windows.emplace_back(window);
		std::shared_ptr<PlatformBaseWindow> newWindow{ MakeWindow(window, createInfo) };
		window->Show();
	}

	void UiApplication::Create(std::unique_ptr<PlatformBaseApplication> platformApp)
	{
		_instance = std::make_shared<UiApplication>(std::move(platformApp));
	}

	UiApplication::UiApplication(std::unique_ptr<PlatformBaseApplication> platformApp)
		: _platformApp{ std::move(platformApp) }
	{

	}

	UiApplication::~UiApplication()
	{
		// InputRouter破棄前に、各ウィンドウのリスナー参照を外す(破棄後の通知防止)。
		for (const std::shared_ptr<UiWindow>& window : _windows)
		{
			if (PlatformBaseWindow* platformWindow{ window->GetPlatformWindow() })
			{
				platformWindow->SetEventListener(nullptr);
			}
		}
	}

	std::shared_ptr<PlatformBaseWindow> UiApplication::MakeWindow(
		std::shared_ptr<UiWindow> uiWindow, const WindowCreateInfo& createInfo)
	{
		// @TODO Must: DPIスケーリングを考慮する。
		// PlatformWindow側は物理スケール。UiWindowは論理スケール。DPIスケーリングを考慮して、UiWindowのサイズを物理スケールに変換する。
		// PlatoformのWindowを作成し、UiWindowと紐づける。
		std::shared_ptr<PlatformBaseWindow> platformWindow = _platformApp->MakeWindow(createInfo);
		uiWindow->SetPlatformWindow(platformWindow);

		// 入力イベントは InputRouter が受ける(ショートカット解決 → ファンアウト)。
		platformWindow->SetEventListener(_inputRouter.get());

		return platformWindow;
	}

	void UiApplication::DrawWindows()
	{
		// 全ウィンドウを同一フレームブラケット内で描く。非可視の窓はスキップ=隠れた swapchain へ
		// Wait/描画/Present しない契約。可視性は自プロセスのフラグに加えて OS 実可視
		// (IsVisibleOnScreen=埋め込み先のエディタがタブ切替で隠した場合も含む)で判定する。
		// 描く窓を先に決めて renderer へ渡す(窓を持たない viewport の撮影を、描かれる窓のどれかへ相乗りさせるため)。
		_windowsToDraw.clear();
		for (const std::shared_ptr<UiWindow>& window : _windows)
		{
			const PlatformBaseWindow* platform{ window->GetPlatformWindow() };
			if (window->IsVisible() && (platform == nullptr || platform->IsVisibleOnScreen()))
			{
				_windowsToDraw.push_back(window.get());
			}
		}
		_renderer->BeginFrame(Span<UiWindow* const>{ _windowsToDraw.data(), _windowsToDraw.size() });
		for (UiWindow* const window : _windowsToDraw)
		{
			_renderer->DrawWindow(window);
		}
		const size_t drawnCount{ _windowsToDraw.size() };
		_renderer->EndFrame();

		// 全窓が隠れているとフレームペーシング(メイン窓 swapchain の待ち/Present)も消えるため、
		// ここで明示的に抑える(バックグラウンド常駐時の CPU/GPU スピン防止)。
		if (drawnCount == 0)
		{
			std::this_thread::sleep_for(std::chrono::milliseconds(16));
		}
	}
}
