#pragma once
#include <ZnAppCore/AppCoreApi.h>
#include <ZnAppCore/PlatformBase/PlatformBaseApplication.h>
#include <ZnAppCore/PlatformBase/InputTypes.h>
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

    class ZNAPPCORE_API WindowsApplication final : public PlatformBaseApplication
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

        /** hWndに対応するウィンドウを探す(見つからなければnullptr)。 */
        [[nodiscard]] WindowsWindow* FindWindow(HWND hWnd) const;
        /** マウスボタンのWM_*を入力イベントへ変換し、ウィンドウ外でも追えるようキャプチャを管理する。 */
        void HandleMouseButton(WindowsWindow& window, MouseButton button, bool pressed);
        /** メッセージ処理時点の修飾キー状態を採取する(GetKeyState=同期状態。フォーカス履歴に依存しない)。 */
        [[nodiscard]] static KeyModifier QueryKeyModifiers();

        std::vector<std::shared_ptr<WindowsWindow>> _windows{};
        HINSTANCE _instanceHandle{ nullptr };
        std::vector<DeferredMessage> _deferredMessages{};

        int32_t _mouseButtonsDown{ 0 };       ///< 押下中のマウスボタン数(SetCapture/ReleaseCapture用)
        wchar_t _highSurrogate{ 0 };          ///< WM_CHARのサロゲートペア上位(UTF-16→UTF-32結合用)
    };

    using PlatformApplication = WindowsApplication;
}