#include "Launcher.h"
#include <ZnAppCore/Application.h>
#include <ZnAppCore/FrameLimiter.h>
#include <ZnAppCore/Window.h>
#include <memory>

namespace zen
{
	int32_t MainRun()
	{
		// --- 初期化 ---
		// アプリケーションとメインウィンドウを生成する。
		// UE の FEngineLoop::Init() / Godot の OS::run() に相当。
		std::unique_ptr<PlatformApplication> app{ PlatformApplication::CreateApplication() };

		const WindowCreateInfo windowInfo{
			.width    = 1280,
			.height   = 720,
			.resizable = true,
			.title    = u8"Zen"
		};
		Window* const mainWindow{ app->MakeWindow(windowInfo) };
		if (!mainWindow)
		{
			// ウィンドウ生成はクリティカルな初期化処理。失敗した場合は終了する。
			return 1;
		}
		mainWindow->Show();

		// --- メインループ ---
		// UE: while (!GIsRequestingExit) { GEngineLoop.Tick(); }
		// Godot: while (!main_loop->iteration(step)) {}
		// Bevy: App::run() が内部でスケジューラを回す
		// ここでは毎フレーム: イベントポンプ → ゲームロジック(Tick) → フレームレート制限
		FrameRateLimiter frameLimiter{ 60 };
		frameLimiter.Start();

		while (!app->IsExitRequested())
		{
			// 1. OS イベント処理（ウィンドウ閉じる/入力など）
			app->PumpEvents();

			// 2. ゲーム・エンジンの Tick（将来的にはここでシステムを呼び出す）

			// 3. フレームレート制限
			frameLimiter.Wait();
			frameLimiter.Start();
		}

		return 0;
	}
}
