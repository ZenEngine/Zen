#pragma once
#include <ZnAppCore/Window.h>
#include <Windows.h>

namespace zen
{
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

        bool InitializeWindow(const WindowCreateInfo& createInfo);
        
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

    private:
        LRESULT WindowProcedure(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam);

        static bool RegisterWindowClass(const HINSTANCE hInstance, HICON icon);
        static LRESULT CALLBACK WndProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam);

        HWND _windowHandle{};      ///< ウィンドウハンドル
        bool _inSuspend{ false };
    };
}