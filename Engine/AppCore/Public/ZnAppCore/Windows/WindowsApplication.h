#pragma once
#include <memory>
#include <vector>
#include <unordered_map>
#include <mutex>

// Forward declaration to avoid including Windows.h in header
struct HWND__;
typedef HWND__* HWND;

namespace zen
{
    class WindowsWindow;
    struct WindowCreateInfo;

    /// @brief Windowsアプリケーションクラス - 複数ウィンドウ対応
    class WindowsApplication
    {
    public:
        WindowsApplication();
        ~WindowsApplication();

        // Disable copy and move
        WindowsApplication(const WindowsApplication&) = delete;
        WindowsApplication& operator=(const WindowsApplication&) = delete;
        WindowsApplication(WindowsApplication&&) = delete;
        WindowsApplication& operator=(WindowsApplication&&) = delete;

        static WindowsApplication* CreateApplication();

        /// @brief アプリケーションメインループを実行
        void Exec();

        /// @brief イベントをポンプする（ノンブロッキング）
        void PumpEvents();

        /// @brief 新しいウィンドウを作成
        /// @param createInfo ウィンドウ作成情報
        /// @return 作成されたウィンドウのポインタ（失敗時はnullptr）
        WindowsWindow* CreateWindow(const WindowCreateInfo& createInfo);

        /// @brief ウィンドウを登録（内部使用）
        void RegisterWindow(HWND hwnd, WindowsWindow* window);

        /// @brief ウィンドウを登録解除（内部使用）
        void UnregisterWindow(HWND hwnd);

        /// @brief HWNDからウィンドウインスタンスを取得
        WindowsWindow* GetWindowByHwnd(HWND hwnd) const;

        /// @brief すべてのウィンドウを取得
        std::vector<WindowsWindow*> GetAllWindows() const;

        /// @brief アクティブなウィンドウ数を取得
        size_t GetWindowCount() const;

        /// @brief アプリケーションを終了要求
        void RequestExit();

        /// @brief 終了要求されているかチェック
        bool IsExitRequested() const noexcept { return _exitRequested; }

    private:
        std::vector<std::unique_ptr<WindowsWindow>> _windows;  ///< 所有しているウィンドウ
        std::unordered_map<HWND, WindowsWindow*> _windowRegistry;  ///< HWND→Windowマップ
        mutable std::mutex _windowMutex;  ///< ウィンドウ操作の排他制御
        bool _exitRequested{ false };  ///< 終了フラグ
        bool _inModalLoop{ false };  ///< モーダルループ中フラグ
    };

    using PlatformApplication = WindowsApplication;
}