#pragma once
#include <Windows.h>
#include <atomic>
#include <cstdint>

namespace zen
{
    struct WindowCreateInfo;

    /// @brief ウィンドウ作成パラメータ（スレッド間通信用）
    /// @brief Window creation parameters for inter-thread communication
    struct WindowThreadCreateParams
    {
        DWORD     dwExStyle;
        LPCWSTR   lpClassName;
        LPCWSTR   lpWindowName;
        DWORD     dwStyle;
        int       X;
        int       Y;
        int       nWidth;
        int       nHeight;
        HWND      hWndParent;
        HMENU     hMenu;
        HINSTANCE hInstance;
        LPVOID    lpParam;
    };

    /// @brief 専用ウィンドウスレッド管理クラス
    /// @brief Dedicated window thread manager class
    /// 
    /// Casey Muratori の DTC (Dedicated Thread Create) アプローチを実装。
    /// すべてのウィンドウ作成・破棄を専用スレッドで処理し、
    /// メインスレッドを Windows のモーダルループから完全に分離します。
    /// 
    /// Implements Casey Muratori's DTC (Dedicated Thread Create) approach.
    /// All window creation/destruction handled on dedicated thread,
    /// completely isolating main thread from Windows modal loops.
    class WindowThread
    {
    public:
        WindowThread();
        ~WindowThread();

        // Disable copy and move
        WindowThread(const WindowThread&) = delete;
        WindowThread& operator=(const WindowThread&) = delete;
        WindowThread(WindowThread&&) = delete;
        WindowThread& operator=(WindowThread&&) = delete;

        /// @brief 専用ウィンドウスレッドを初期化して開始
        /// @return 成功時 true、失敗時 false
        bool Initialize();

        /// @brief スレッドを停止してクリーンアップ
        void Shutdown();

        /// @brief 専用スレッドでウィンドウを作成（ブロッキング）
        /// @param info ウィンドウ作成情報
        /// @return 作成されたウィンドウハンドル、失敗時は nullptr
        HWND CreateWindowOnThread(const WindowCreateInfo& info);

        /// @brief 専用スレッドでウィンドウを破棄（ブロッキング）
        /// @param hwnd 破棄するウィンドウハンドル
        void DestroyWindowOnThread(HWND hwnd);

        /// @brief スレッドが初期化済みか確認
        /// @return 初期化済みなら true
        [[nodiscard]] bool IsInitialized() const noexcept
        {
            return _initialized;
        }

        /// @brief ウィンドウスレッドの ID を取得
        /// @return スレッド ID
        [[nodiscard]] DWORD GetThreadID() const noexcept
        {
            return _threadID;
        }

        /// @brief サービスウィンドウハンドルを取得（内部使用）
        /// @return サービスウィンドウハンドル
        [[nodiscard]] HWND GetServiceWindow() const noexcept
        {
            return _serviceWindow;
        }

    private:
        /// @brief ウィンドウスレッドのエントリポイント
        static DWORD WINAPI ThreadProc(LPVOID param);

        /// @brief サービスウィンドウのウィンドウプロシージャ
        /// CREATE_WINDOW_ON_THREAD と DESTROY_WINDOW_ON_THREAD メッセージを処理
        static LRESULT CALLBACK ServiceWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

        /// @brief ウィンドウスレッドのメインループ
        void ThreadMain();

        /// @brief サービスウィンドウを作成
        bool CreateServiceWindow();

        HANDLE _threadHandle{ nullptr };  ///< スレッドハンドル
        DWORD _threadID{ 0 };              ///< スレッド ID
        HWND _serviceWindow{ nullptr };    ///< サービスウィンドウ（非表示）
        std::atomic<bool> _running{ false }; ///< スレッド実行中フラグ
        std::atomic<bool> _initialized{ false }; ///< 初期化完了フラグ
    };

    // Custom message IDs for inter-thread communication
    // スレッド間通信用のカスタムメッセージ ID
    constexpr UINT WM_CREATE_WINDOW_ON_THREAD = WM_USER + 0x1000;
    constexpr UINT WM_DESTROY_WINDOW_ON_THREAD = WM_USER + 0x1001;
    constexpr UINT WM_SHUTDOWN_WINDOW_THREAD = WM_USER + 0x1002;
}
