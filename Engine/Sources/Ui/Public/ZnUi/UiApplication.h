#pragma once
#include <ZnUi/UiApi.h>
#include <vector>
#include <memory>

namespace zen
{
	class UiWindow;
	class UiRenderer;
	class PlatformBaseApplication;
	class PlatformBaseWindow;
	class InputRouter;
	class ImGuiInputBackend;
	class IWindowEventListener;
	struct WindowCreateInfo;

	class ZNUI_API UiApplication final
	{
	public:
		static void Initialize(const std::shared_ptr<UiRenderer>& renderer);

		/** デバイス破棄前に呼ぶこと(レンダラ・スワップチェーンを解放する)。 */
		static void Shutdown();

		static UiApplication* GetInstance()
		{
			return _instance.get();
		}

		void Tick();
		//--- Tick を段に分けた入口(sim と描画を重ねるモード。Tick = PumpMessages → DrawWindows)---
		/** OS メッセージの処理(ウィンドウのスレッド = メインスレッド)。false = 終了要求が来た(描かない)。 */
		bool PumpMessages();
		/** 見えている窓の ImGui をゲーム側で構築する(UiRenderer::BuildWindowUi)。描画の連鎖を蹴る前に呼ぶ。 */
		void BuildWindowUi();
		/** 全窓を描く(描画の連鎖。メッセージの処理はしない)。 */
		void DrawWindows();

		[[nodiscard]] bool IsExitRequested() const;

		void AddWindow(std::shared_ptr<UiWindow> window);

		/** 生成パラメータ(タイトル/サイズ等)を指定して追加する(プレビュー等の追加ウィンドウ用)。 */
		void AddWindow(std::shared_ptr<UiWindow> window, const WindowCreateInfo& createInfo);

		/** 入力イベントの下流リスナーを登録する(InputRouter のファンアウトに追加。非所有)。 */
		void AddInputListener(IWindowEventListener* listener);

		UiRenderer* GetRenderer() const { return _renderer.get(); }

		/** プラットフォーム層(クリップボード等の OS サービス。所有はこちら)。 */
		[[nodiscard]] PlatformBaseApplication* GetPlatformApplication() const noexcept { return _platformApp.get(); }

		/** メイン(最初に追加した)ウィンドウのプラットフォーム窓。無ければ nullptr。 */
		[[nodiscard]] PlatformBaseWindow* GetMainPlatformWindow() const noexcept;
		UiApplication(std::unique_ptr<PlatformBaseApplication> platformApp);
		~UiApplication();

	private:
		static void Create(std::unique_ptr<PlatformBaseApplication> platformApp);

		std::shared_ptr<PlatformBaseWindow> MakeWindow(
			std::shared_ptr<UiWindow> uiWindow, const WindowCreateInfo& createInfo);


		UiApplication(const UiApplication&) = delete;
		UiApplication& operator=(const UiApplication&) = delete;

		static std::shared_ptr<UiApplication> _instance;

		std::unique_ptr<PlatformBaseApplication> _platformApp;
		std::vector<std::shared_ptr<UiWindow>> _windows;
		std::vector<UiWindow*> _windowsToDraw; // DrawWindows の作業用(このフレームに描く窓。容量を使い回す)
		std::shared_ptr<UiRenderer> _renderer;

		//--- 入力層: window の listener は InputRouter。未消費イベントを ImGui入力バックエンドと
		//    レンダラ(リサイズ)へファンアウトする。ショートカット/IO供給はここに集約(レンダラは持たない)。
		std::unique_ptr<ImGuiInputBackend> _imguiInput;
		std::unique_ptr<InputRouter> _inputRouter;
	};
}
