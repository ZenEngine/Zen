# ZnAppCore Module

## Overview (概要)

ZnAppCoreモジュールは、Zenエンジンのアプリケーション基盤を提供します。
プラットフォーム固有のウィンドウ管理とメッセージループを抽象化し、商用グレードのアプリケーション開発を可能にします。

The ZnAppCore module provides the application foundation for the Zen engine. It abstracts platform-specific window management and message loops, enabling commercial-grade application development.

## Key Features (主な機能)

### 1. Multiple Window Support (複数ウィンドウ対応)
- 1つのアプリケーションで複数のウィンドウを同時に管理
- スレッドセーフなウィンドウレジストリ
- 動的なウィンドウ作成・破棄

### 2. Non-Blocking Message Loop (ノンブロッキングメッセージループ)
- ウィンドウドラッグ中もメッセージループが凍結しない
- `WM_ENTERSIZEMOVE`/`WM_EXITSIZEMOVE`によるモーダルループ検出
- タイマーベースの更新により、モーダル操作中も継続的な処理が可能

### 3. Commercial-Grade Design (商用レベルの設計)
- RAII パターンによるリソース管理
- スレッドセーフな操作
- 適切なエラーハンドリング
- 明示的なコピー/ムーブの禁止

## Architecture (アーキテクチャ)

```
WindowsApplication (アプリケーション管理)
├── Window Registry (ウィンドウレジストリ)
│   └── HWND → WindowsWindow* マッピング
├── Window Ownership (ウィンドウ所有権)
│   └── std::vector<unique_ptr<WindowsWindow>>
└── Message Loop (メッセージループ)
    ├── Normal Mode (通常モード): PeekMessage/DispatchMessage
    └── Modal Mode (モーダルモード): WM_TIMER による継続的な更新

WindowsWindow (ウィンドウ管理)
├── Window Handle (HWND)
├── Message Routing (メッセージルーティング)
│   └── WndProc → WindowProcedure
└── Modal Loop Handling (モーダルループ処理)
    ├── WM_ENTERSIZEMOVE: タイマー開始
    └── WM_EXITSIZEMOVE: タイマー停止
```

## Usage Example (使用例)

```cpp
#include <ZnAppCore/Application.h>
#include <ZnAppCore/Window.h>

using namespace zen;

int main()
{
    // アプリケーションを作成
    auto* app = PlatformApplication::CreateApplication();
    
    // 最初のウィンドウを作成
    WindowCreateInfo info1{};
    info1.width = 1280;
    info1.height = 720;
    info1.title = u8"Main Window";
    info1.resizable = true;
    
    auto* window1 = app->CreateWindow(info1);
    if (window1)
    {
        window1->Show();
    }
    
    // 2番目のウィンドウを作成
    WindowCreateInfo info2{};
    info2.width = 800;
    info2.height = 600;
    info2.title = u8"Secondary Window";
    info2.resizable = true;
    
    auto* window2 = app->CreateWindow(info2);
    if (window2)
    {
        window2->Show();
    }
    
    // メインループを実行（すべてのウィンドウが閉じられるまで継続）
    app->Exec();
    
    // クリーンアップ（デストラクタで自動的に行われる）
    delete app;
    
    return 0;
}
```

## Modal Loop Handling (モーダルループ処理)

### The Problem (問題)
Windowsでは、ウィンドウをドラッグやリサイズするとき、システムが**モーダルメッセージループ**に入ります。
この間、通常の`PeekMessage`ループは実行されず、アプリケーションのロジック更新やレンダリングが停止します。

When dragging or resizing windows on Windows, the system enters a **modal message loop**. During this time, the normal `PeekMessage` loop doesn't execute, and application logic updates and rendering stop.

### The Solution (解決策)
1. `WM_ENTERSIZEMOVE`メッセージを受信したら、タイマーを開始
2. タイマー（約60 FPS、16ms間隔）により定期的に`WM_TIMER`メッセージが送られる
3. `WM_TIMER`ハンドラで、アプリケーションのロジック更新や描画を実行
4. `WM_EXITSIZEMOVE`メッセージでタイマーを停止

```cpp
case WM_ENTERSIZEMOVE:
    // Start timer to continue processing during modal loop
    ::SetTimer(hWnd, MODAL_LOOP_TIMER_ID, 16, nullptr);  // ~60 FPS
    return 0;

case WM_TIMER:
    if (wParam == MODAL_LOOP_TIMER_ID)
    {
        // Continue application logic and rendering here
        // TODO: Add delegate callback
        return 0;
    }
    break;

case WM_EXITSIZEMOVE:
    // Stop timer when modal loop ends
    ::KillTimer(hWnd, MODAL_LOOP_TIMER_ID);
    return 0;
```

## Thread Safety (スレッドセーフ)

すべてのウィンドウ操作は`std::mutex`で保護されており、マルチスレッド環境でも安全です。

All window operations are protected by `std::mutex` and are safe in multi-threaded environments.

```cpp
std::lock_guard<std::mutex> lock(_windowMutex);
_windows.push_back(std::move(window));
_windowRegistry[hwnd] = windowPtr;
```

## Resource Management (リソース管理)

RAIIパターンを使用して、リソースが適切に解放されることを保証します：
- ウィンドウは`std::unique_ptr`で管理
- デストラクタで自動的にクリーンアップ
- コピーとムーブは明示的に禁止

RAII pattern ensures proper resource cleanup:
- Windows managed by `std::unique_ptr`
- Automatic cleanup in destructors
- Copy and move explicitly disabled

## Future Improvements (今後の改善)

1. **イベントデリゲートシステム**
   - `onWindowResized`, `onWindowClose` などのコールバック
   - 現在はコメントアウトされている

2. **ロギングフレームワーク**
   - エラーや警告の詳細なロギング
   - デバッグ支援

3. **パフォーマンス最適化**
   - ウィンドウ数が多い場合の最適化
   - メッセージ処理のプロファイリング

4. **クロスプラットフォーム対応**
   - Linux (X11/Wayland) サポート
   - macOS (Cocoa) サポート

## License

MIT License - See LICENSE file in repository root.

## Contributors

- kihoku (@kihoku) - Core architecture and implementation
