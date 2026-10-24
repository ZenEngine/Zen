#pragma once
#include <ZnAppCore/AppCoreApi.h>
#include <ZnAppCore/PlatformBase/PlatformBaseApplication.h>
#include <ZnAppCore/PlatformBase/InputTypes.h>
#include <Windows.h>
#include <string>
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

        [[nodiscard]] bool GetClipboardText(String& out) override;
        bool SetClipboardText(StringView text) override;

        MessageBoxResult ShowMessageBox(PlatformBaseWindow* owner, StringView title, StringView text,
            MessageBoxButtons buttons, MessageBoxIcon icon) override;
        bool ShowOpenFileDialog(const FileDialogOptions& options, TArray<String>& outPaths) override;
        bool ShowSaveFileDialog(const FileDialogOptions& options, String& outPath) override;
        bool ShowFolderDialog(const FileDialogOptions& options, String& outPath) override;

        ~WindowsApplication() override;

        /** D&D(WindowsDropTarget)から: hWnd の窓のリスナーへファイル D&D を通知する。 */
        [[nodiscard]] bool DispatchFileDrag(HWND hWnd, const FileDragEvent& event);
    private:
        /** WM_IME_COMPOSITION の文字列(GCS_COMPSTR/GCS_RESULTSTR)を UTF-8 で読み、リスナーへ通知する。 */
        [[nodiscard]] bool DispatchImeString(WindowsWindow& window, HIMC context, DWORD what, ImeCompositionKind kind);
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
        std::vector<std::pair<HWND, struct IDropTarget*>> _dropTargets{};	///< RegisterDragDrop 済みの窓(dtor で Revoke)
        bool _oleInitialized{ false };
        HINSTANCE _instanceHandle{ nullptr };
        std::vector<DeferredMessage> _deferredMessages{};

        int32_t _mouseButtonsDown{ 0 };       ///< 押下中のマウスボタン数(SetCapture/ReleaseCapture用)
        wchar_t _highSurrogate{ 0 };          ///< WM_CHARのサロゲートペア上位(UTF-16→UTF-32結合用)
        bool _listenerOwnsComposition{ false }; ///< IME 合成をリスナーが所有中(既定の合成窓/WM_IME_CHAR を抑止)
        std::u8string _imeUtf8{};             ///< IME 文字列の UTF-8 変換バッファ(容量再利用)
    };

    using PlatformApplication = WindowsApplication;
}