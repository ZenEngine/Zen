# Dedicated Thread Create (DTC) Analysis

## 現在の実装 vs. Casey Muratori の DTC アプローチ比較

### Executive Summary (要約)

Casey Muratori の DTC (Dedicated Thread Create) アプローチは、ウィンドウの作成・破棄を専用スレッドで処理することで、Windows のモーダルループによるブロッキングを**完全に**回避します。

現在の実装（タイマーベース）は動作しますが、DTC アプローチの方が**リアルタイムレンダリングアプリケーションには優れています**。

---

## 1. Current Implementation (現在の実装)

### Architecture (アーキテクチャ)

```
Main Thread
├── WindowsApplication
│   ├── CreateWindow() - メインスレッドで実行
│   ├── PumpEvents() - メインスレッドで実行
│   └── Message Loop
│       ├── Normal: PeekMessage/DispatchMessage
│       └── During Drag: WM_TIMER (16ms) で更新継続
└── WindowsWindow
    ├── WindowProcedure()
    └── Modal Detection:
        ├── WM_ENTERSIZEMOVE → SetTimer()
        └── WM_EXITSIZEMOVE → KillTimer()
```

### How It Works (動作原理)

1. ユーザーがウィンドウをドラッグ開始
2. Windows が **モーダルメッセージループ**に入る
3. `WM_ENTERSIZEMOVE` が発火、タイマー開始
4. タイマーが 16ms ごとに `WM_TIMER` を送信
5. `WM_TIMER` ハンドラでアプリケーションロジック実行
6. ドラッグ終了で `WM_EXITSIZEMOVE`、タイマー停止

### Pros (利点)

✅ シンプルな実装  
✅ 単一スレッド（同期不要）  
✅ 既存コードの変更が少ない  
✅ 60 FPS での更新（ドラッグ中も）  
✅ 理解しやすい  

### Cons (欠点)

❌ 依然として Windows のモーダルループの影響を受ける  
❌ タイマーの精度に依存（16ms は保証されない）  
❌ ドラッグ中は `PeekMessage` ループが実行されない  
❌ 真のリアルタイム性能ではない  
❌ 複雑なレンダリングでは不十分な可能性  

---

## 2. DTC Approach (Casey Muratori のアプローチ)

### Architecture (アーキテクチャ)

```
WinMain (Startup Thread) ← プログラムエントリポイント
├── Create Service Window
├── Start Main Thread
└── Message Loop (永続)
    ├── GetMessage() ← ブロッキング
    ├── Forward selected messages to Main Thread
    └── DispatchMessage() for window operations

Main Thread ← アプリケーションロジック
├── Register Window Classes
├── Send CREATE_DANGEROUS_WINDOW to Service
├── Application Loop (PeekMessage)
│   ├── Handle forwarded messages
│   ├── Rendering
│   └── Game logic
└── Send DESTROY_DANGEROUS_WINDOW to Service

Window Thread (= Startup Thread)
├── Service Window (hidden)
├── Handle CREATE_DANGEROUS_WINDOW
│   └── CreateWindowEx() on THIS thread
├── Handle DESTROY_DANGEROUS_WINDOW
│   └── DestroyWindow() on THIS thread
└── Forward messages to Main Thread
    └── PostThreadMessage()
```

### How It Works (動作原理)

1. **Startup Thread** が専用ウィンドウスレッドになる
2. サービスウィンドウ（非表示）を作成
3. **Main Thread** を起動（アプリケーションロジック）
4. Main Thread がウィンドウを作りたい時：
   - `SendMessage(ServiceWindow, CREATE_DANGEROUS_WINDOW, ...)`
   - Window Thread で `CreateWindowEx()` 実行
   - 作成されたウィンドウの HWND を返す
5. 作成されたウィンドウのメッセージは **Window Thread** で処理
6. Window Thread が必要なメッセージを Main Thread に転送
7. Main Thread は **完全に自由**（ブロックされない）

### Key Code Patterns (主要なコードパターン)

#### Service Window Procedure

```cpp
static LRESULT CALLBACK ServiceWndProc(HWND Window, UINT Message, WPARAM WParam, LPARAM LParam)
{
    switch (Message)
    {
        case CREATE_DANGEROUS_WINDOW:
        {
            the_baby *Baby = (the_baby *)WParam;
            Result = (LRESULT)CreateWindowExW(Baby->dwExStyle, ...);
        } break;

        case DESTROY_DANGEROUS_WINDOW:
        {
            DestroyWindow((HWND)WParam);
        } break;
    }
    return Result;
}
```

#### Display Window Procedure (runs on Window Thread)

```cpp
static LRESULT CALLBACK DisplayWndProc(HWND Window, UINT Message, WPARAM WParam, LPARAM LParam)
{
    switch (Message)
    {
        case WM_CLOSE:
        case WM_MOUSEMOVE:
        case WM_CHAR:
        {
            // Forward to Main Thread
            PostThreadMessageW(MainThreadID, Message, WParam, LParam);
        } break;

        default:
        {
            Result = DefWindowProcW(Window, Message, WParam, LParam);
        } break;
    }
    return Result;
}
```

#### Main Thread Creating Window

```cpp
// From Main Thread
HWND window = (HWND)SendMessageW(ServiceWindow, CREATE_DANGEROUS_WINDOW, (WPARAM)&params, 0);
```

### Pros (利点)

✅ **完全な分離**: Main Thread は Windows のモーダルループの影響を**全く**受けない  
✅ **リアルタイム性能**: ドラッグ中も Main Thread は自由に実行  
✅ **予測可能なフレームタイミング**: タイマーに依存しない  
✅ **ゲームエンジンに最適**: 一定のフレームレートを保証  
✅ **真の並行処理**: Window Thread と Main Thread が独立  
✅ **業界標準**: Casey Muratori（Handmade Hero）が推奨  

### Cons (欠点)

❌ 複雑な実装（マルチスレッド）  
❌ スレッド間通信が必要  
❌ デバッグが難しい  
❌ メッセージ転送のオーバーヘッド  
❌ 非同期操作（CreateWindow の結果を待つ必要）  
❌ すべてのウィンドウ操作を専用スレッド経由で行う必要  

---

## 3. Performance Comparison (パフォーマンス比較)

### Scenario: User Drags Window While Rendering (ドラッグ中のレンダリング)

#### Current Implementation (Timer-Based)

```
Frame 1: Render (normal)
Frame 2: Render (normal)
[User starts dragging]
Frame 3: Windows enters modal loop → WM_ENTERSIZEMOVE → SetTimer()
Frame 4: BLOCKED until WM_TIMER (up to 16ms delay)
Frame 5: WM_TIMER fires → Can render
Frame 6: BLOCKED until WM_TIMER (up to 16ms delay)
Frame 7: WM_TIMER fires → Can render
...
[User stops dragging]
Frame N: WM_EXITSIZEMOVE → KillTimer()
Frame N+1: Normal rendering resumes
```

**Frame Time During Drag**: ~16ms (best case), up to 32ms (worst case)  
**Frame Rate During Drag**: ~30-60 FPS (variable)  

#### DTC Implementation (Dedicated Thread)

```
Frame 1: Render (normal)
Frame 2: Render (normal)
[User starts dragging on Window Thread]
Frame 3: Render (normal) ← Main Thread UNAFFECTED
Frame 4: Render (normal) ← Main Thread UNAFFECTED
Frame 5: Render (normal) ← Main Thread UNAFFECTED
Frame 6: Render (normal) ← Main Thread UNAFFECTED
...
[User stops dragging on Window Thread]
Frame N: Render (normal) ← Main Thread NEVER BLOCKED
Frame N+1: Render (normal)
```

**Frame Time During Drag**: Consistent (e.g., 16.67ms for 60 FPS)  
**Frame Rate During Drag**: Stable 60 FPS (or whatever target rate)  

### Memory Overhead (メモリオーバーヘッド)

| Implementation | Additional Memory |
|----------------|-------------------|
| Current (Timer) | ~0 bytes (no additional thread) |
| DTC (Thread) | ~1-2 MB (thread stack) + message queue |

### CPU Overhead (CPU オーバーヘッド)

| Implementation | Additional CPU |
|----------------|----------------|
| Current (Timer) | Timer interrupts (~60/sec during drag) |
| DTC (Thread) | Thread context switches + message forwarding |

**Verdict**: DTC has slightly higher overhead, but **provides guaranteed performance**.

---

## 4. Use Case Analysis (ユースケース分析)

### When Current Implementation is Sufficient (現在の実装で十分な場合)

✅ **ビジネスアプリケーション**  
- UI が主体でレンダリングは補助的  
- 多少のフレームドロップは許容範囲  

✅ **ツールアプリケーション**  
- エディタ、デザインツールなど  
- リアルタイム性よりも機能が重要  

✅ **プロトタイプ・学習目的**  
- シンプルさが優先される  

### When DTC Approach is Required (DTC アプローチが必要な場合)

✅ **ゲームエンジン** ⭐ **最重要**  
- 一定のフレームレートが必須  
- ドラッグ中もゲームロジック実行  

✅ **リアルタイムシミュレーション**  
- 物理演算が止まってはいけない  
- 予測可能な動作が必要  

✅ **ビデオエディタ・レンダラー**  
- リアルタイムプレビュー  
- ドラッグ中も再生継続  

✅ **オーディオアプリケーション**  
- 音声が途切れてはいけない  
- 低レイテンシが必要  

✅ **商用製品で品質を重視**  
- ユーザー体験の一貫性  
- プロフェッショナルな印象  

---

## 5. Implementation Complexity (実装の複雑さ)

### Current Implementation

```cpp
// Simple - just add timer handlers
case WM_ENTERSIZEMOVE:
    ::SetTimer(hWnd, TIMER_ID, 16, nullptr);
    return 0;

case WM_TIMER:
    if (wParam == TIMER_ID)
    {
        // Continue processing
        return 0;
    }
    break;
```

**Lines of Code**: ~50 lines  
**Concepts Required**: Basic Win32, timers  
**Difficulty**: ⭐⭐☆☆☆ (Easy)  

### DTC Implementation

```cpp
// Complex - need multiple threads, message forwarding, synchronization
struct WindowThreadData
{
    HWND serviceWindow;
    std::atomic<bool> running;
    std::mutex mutex;
    std::condition_variable cv;
};

DWORD WINAPI WindowThreadProc(LPVOID param);
DWORD WINAPI MainThreadProc(LPVOID param);

// Service window for thread communication
static LRESULT CALLBACK ServiceWndProc(...);

// Display window forwards messages
static LRESULT CALLBACK DisplayWndProc(...);

// Main thread uses SendMessage to create windows
HWND CreateWindowOnDedicatedThread(...);
```

**Lines of Code**: ~300-500 lines  
**Concepts Required**: Win32, multi-threading, synchronization, message passing  
**Difficulty**: ⭐⭐⭐⭐☆ (Advanced)  

---

## 6. Migration Path (移行パス)

### Option 1: Replace Current Implementation (現在の実装を置き換え)

**Pros**:
- Single implementation
- Cleaner architecture
- Best performance

**Cons**:
- Breaking change
- Higher risk
- More testing needed

### Option 2: Add DTC as Alternative (DTC を代替として追加)

**Pros**:
- Backward compatible
- Users can choose
- Lower risk

**Cons**:
- Two implementations to maintain
- More complex codebase
- Potential confusion

### Option 3: Hybrid Approach (ハイブリッド)

**Pros**:
- Automatic selection based on use case
- Best of both worlds

**Cons**:
- Most complex
- Runtime overhead for detection

---

## 7. Recommendation (推奨事項)

### For Zen Engine (Zenエンジンの場合)

**YES**, implement the DTC approach because:

1. ✅ **Zen is a game engine** - リアルタイム性能が必須
2. ✅ **Commercial quality** - 商用レベルの品質を目指している
3. ✅ **Competitive advantage** - 他のエンジンとの差別化
4. ✅ **Industry best practice** - 業界標準の手法
5. ✅ **Future-proof** - 将来の拡張に対応

### Implementation Strategy (実装戦略)

**Phase 1: Add DTC Implementation** (2-3 days)
- [ ] Create dedicated window thread infrastructure
- [ ] Implement service window for communication
- [ ] Move CreateWindow/DestroyWindow to dedicated thread
- [ ] Message forwarding system
- [ ] Thread-safe synchronization

**Phase 2: Update WindowsApplication** (1-2 days)
- [ ] Integrate DTC into WindowsApplication class
- [ ] Update API to be thread-aware
- [ ] Handle async window creation
- [ ] Error handling for thread operations

**Phase 3: Testing & Documentation** (2-3 days)
- [ ] Test with multiple windows
- [ ] Test drag/resize behavior
- [ ] Performance benchmarks
- [ ] Update documentation
- [ ] Migration guide

**Phase 4: Cleanup** (1 day)
- [ ] Option: Keep timer approach as fallback?
- [ ] Or remove timer approach entirely
- [ ] Final code review

**Total Estimated Time**: 6-9 days

---

## 8. Technical Challenges (技術的な課題)

### Challenge 1: Thread Synchronization (スレッド同期)

**Problem**: Window creation is now asynchronous  
**Solution**: Use `SendMessage` (blocking) for synchronous behavior

### Challenge 2: Message Forwarding (メッセージ転送)

**Problem**: Which messages to forward to main thread?  
**Solution**: Define clear policy (input, close, destroy, etc.)

### Challenge 3: Window Ownership (ウィンドウ所有権)

**Problem**: Windows created on different thread  
**Solution**: Maintain registry on main thread, handle creation on window thread

### Challenge 4: Error Handling (エラーハンドリング)

**Problem**: Errors occur on different thread  
**Solution**: Return error codes through SendMessage, log on main thread

### Challenge 5: Debugging (デバッグ)

**Problem**: Multi-threaded bugs are hard to diagnose  
**Solution**: Comprehensive logging, thread-aware debugger usage

---

## 9. Code Structure (コード構造)

### New Classes/Files Needed (必要な新規クラス/ファイル)

```
Engine/AppCore/
├── Public/ZnAppCore/Windows/
│   ├── WindowsApplication.h (update)
│   ├── WindowsWindow.h (update)
│   └── WindowThread.h (NEW)
└── Private/Windows/
    ├── WindowsApplication.cpp (update)
    ├── WindowsWindow.cpp (update)
    └── WindowThread.cpp (NEW)
```

### WindowThread.h (NEW)

```cpp
namespace zen
{
    class WindowThread
    {
    public:
        WindowThread();
        ~WindowThread();

        // Start the dedicated window thread
        bool Initialize();

        // Stop the thread
        void Shutdown();

        // Create window on dedicated thread (blocking)
        HWND CreateWindowOnThread(const WindowCreateInfo& info);

        // Destroy window on dedicated thread (blocking)
        void DestroyWindowOnThread(HWND hwnd);

        // Get thread ID
        DWORD GetThreadID() const;

    private:
        static DWORD WINAPI ThreadProc(LPVOID param);
        static LRESULT CALLBACK ServiceWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

        HANDLE _threadHandle;
        DWORD _threadID;
        HWND _serviceWindow;
        std::atomic<bool> _running;
    };
}
```

---

## 10. Conclusion (結論)

### Summary (要約)

| Aspect | Current (Timer) | DTC (Thread) | Winner |
|--------|----------------|--------------|--------|
| **Simplicity** | ⭐⭐⭐⭐⭐ | ⭐⭐☆☆☆ | Current |
| **Performance** | ⭐⭐⭐☆☆ | ⭐⭐⭐⭐⭐ | DTC |
| **Real-time** | ⭐⭐⭐☆☆ | ⭐⭐⭐⭐⭐ | DTC |
| **Maintainability** | ⭐⭐⭐⭐☆ | ⭐⭐⭐☆☆ | Current |
| **Game Engine Fit** | ⭐⭐⭐☆☆ | ⭐⭐⭐⭐⭐ | DTC |

### Final Recommendation (最終推奨)

**Implement the DTC approach for Zen Engine.**

理由:
1. ゲームエンジンとしてのリアルタイム性能が最優先
2. 商用レベルの品質を目指すプロジェクト
3. Casey Muratori の業界実績のある手法
4. 競合エンジンとの差別化要因
5. 将来の拡張性

ただし、**段階的に実装**することを推奨:
- Phase 1: DTC 実装を追加（既存コードは保持）
- Phase 2: テストと検証
- Phase 3: デフォルトを DTC に切り替え
- Phase 4: 旧実装を削除（または fallback として保持）

---

**Document Version**: 1.0  
**Date**: 2026-02-08  
**Author**: GitHub Copilot  
**Status**: 📋 Analysis Complete - Ready for Implementation
