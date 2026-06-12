#pragma once
#include <ZnAppCore/PlatformBase/PlatformBaseApplication.h>
#include <Windows.h>
#include <vector>


namespace zen
{
    class WindowsWindow;

    /**
	* ウィンドウズのメッセージを遅延処理するための構造体。
    */
    struct DeferredMessage final
    {
        DeferredMessage(HWND windowHandle, UINT message, WPARAM wParam, LPARAM lParam)
            : hWnd(windowHandle), message(message), wParam(wParam), lParam(lParam)
        {
        }

        HWND hWnd;
        UINT message;
        WPARAM wParam;
        LPARAM lParam;
	};

    class WindowsApplication final : public PlatformBaseApplication
    {
    public:
        static std::unique_ptr<WindowsApplication> CreateApplication();

        std::shared_ptr<PlatformBaseWindow> MakeWindow(const WindowCreateInfo& createInfo) override;

        /// OSメッセージをポンプし、キューイングされた遅延メッセージを処理します。
        void PumpMessages() override;

        /// キューイングされた遅延メッセージをすべて処理します。
        void ProcessDeferredEvents();
    private:
        WindowsApplication(HINSTANCE hInstance, HICON icon);

        LRESULT ProcessMessage(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam);
        void ProcessDeferredMessage(const DeferredMessage& message);
		void EnqueueMessage(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam);
        static LRESULT CALLBACK WndProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam);
        static bool RegisterWindowClass(const HINSTANCE hInstance, HICON icon);

        std::vector<std::shared_ptr<WindowsWindow>> _windows{};
        HINSTANCE _instanceHandle{ nullptr };
        std::vector<DeferredMessage> _deferredMessages{};
    };

    using PlatformApplication = WindowsApplication;
}