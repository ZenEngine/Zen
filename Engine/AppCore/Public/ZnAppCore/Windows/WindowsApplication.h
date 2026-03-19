#pragma once
#include <ZnAppCore/PlatformBase/PlatformBaseApplication.h>
#include <Windows.h>
#include <vector>

namespace zen
{
    class WindowsWindow;
    class WindowsApplication final : public PlatformBaseApplication
    {
    public:
        static WindowsApplication* CreateApplication();

        std::shared_ptr<PlatformBaseWindow> MakeWindow(const WindowCreateInfo& createInfo) override;

        /// キューイングされた遅延メッセージをすべて処理します。
        void ProcessDeferredEvents();
        /// 遅延メッセージを一つ処理します。
        void ProcessDeferredMessage();
    private:
        WindowsApplication(HINSTANCE hInstance, HICON icon);

        LRESULT ProcessMessage(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam);
        static LRESULT CALLBACK WndProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam);
        static bool RegisterWindowClass(const HINSTANCE hInstance, HICON icon);

		std::vector<std::shared_ptr<WindowsWindow>> _windows;
        HINSTANCE _instanceHandle;
    };

    using PlatformApplication = WindowsApplication;
}