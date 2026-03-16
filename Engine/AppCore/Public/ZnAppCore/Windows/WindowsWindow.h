#pragma once
#include <ZnAppCore/Window.h>
#include <Windows.h>

namespace zen
{
    class WindowsWindow final : public Window
    {
    public:

        bool InitializeWindow(const WindowCreateInfo& createInfo);

        void Show() override;

        [[nodiscard]] HWND GetHwnd() const noexcept
        {
            return _windowHandle;
        }

    private:
        LRESULT WindowProcedure(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam);

        static bool RegisterWindowClass(const HINSTANCE hInstance, HICON icon);
        static LRESULT CALLBACK WndProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam);

        HWND _windowHandle{};      ///< ウィンドウハンドル
        bool _inSuspend{ false };
    };
}