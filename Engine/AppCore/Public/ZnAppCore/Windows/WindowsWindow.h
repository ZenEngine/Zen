#pragma once
#include <ZnAppCore/Window.h>
#include <Windows.h>

namespace zen
{
    class WindowThread;

    class WindowsWindow : public Window
    {
    public:
        WindowsWindow() = default;
        ~WindowsWindow() override;

        // Disable copy and move
        WindowsWindow(const WindowsWindow&) = delete;
        WindowsWindow& operator=(const WindowsWindow&) = delete;
        WindowsWindow(WindowsWindow&&) = delete;
        WindowsWindow& operator=(WindowsWindow&&) = delete;

        /// @brief ウィンドウを初期化（通常モード：このスレッドで作成）
        /// @brief Initialize window (normal mode: create on this thread)
        bool InitializeWindow(const WindowCreateInfo& createInfo);
        
        /// @brief ウィンドウを初期化（DTCモード：専用スレッドで作成）
        /// @brief Initialize window (DTC mode: create on dedicated thread)
        /// @param createInfo ウィンドウ作成情報
        /// @param windowThread 専用ウィンドウスレッド
        /// @return 成功時 true、失敗時 false
        bool InitializeWindowOnThread(const WindowCreateInfo& createInfo, WindowThread* windowThread);
        
        void Show();
        void Hide();
        void Close();
        
        [[nodiscard]] HWND GetHwnd() const noexcept
        {
            return _windowHandle;
        }

        [[nodiscard]] bool IsValid() const noexcept
        {
            return _windowHandle != nullptr;
        }

        /// @brief ウィンドウクラスを登録（WindowThreadから使用可能）
        /// @brief Register window class (can be used from WindowThread)
        static bool RegisterWindowClass(const HINSTANCE hInstance, HICON icon);
        
        /// @brief ウィンドウプロシージャ（WindowThreadから使用可能）
        /// @brief Window procedure (can be used from WindowThread)
        static LRESULT CALLBACK WndProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam);

    private:
        LRESULT WindowProcedure(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam);

        HWND _windowHandle{};      ///< ウィンドウハンドル
        bool _inSuspend{ false };
        WindowThread* _windowThread{ nullptr };  ///< 専用スレッド（DTCモード時のみ）
    };
}