#pragma once
#include <ZnAppCore/AppCoreApi.h>
#include <ZnAppCore/PlatformBase/PlatformBaseWindow.h>
#include <Windows.h>

namespace zen
{
    class ZNAPPCORE_API WindowsWindow final : public PlatformBaseWindow
    {
    public:
        static std::shared_ptr<WindowsWindow> Make();

        bool InitializeWindow(const WindowCreateInfo& createInfo, HMODULE hInstance);

        [[nodiscard]] HWND GetHwnd() const noexcept
        {
            return _windowHandle;
        }

        void Show() override;
        void Hide() override;
        [[nodiscard]] bool IsVisibleOnScreen() const override;
        void* GetWindowHandle() const noexcept override
        {
            return _windowHandle;
		}

        void GetClientSize(uint32_t& outWidth, uint32_t& outHeight) const override;
        [[nodiscard]] float GetDpiScale() const override;
        [[nodiscard]] float GetPenPressure() const override { return _penActive ? _penPressure : 1.0f; }
        [[nodiscard]] bool IsPenActive() const override { return _penActive; }
        /** WM_POINTER*(WindowsApplication)から: ペンの接触中は圧を、離れた/ペン以外なら active=false。 */
        void SetPenState(bool active, float pressure) noexcept { _penActive = active; _penPressure = pressure; }
        void SetCursorShape(CursorShape shape) override;
        void SetImeCompositionPosition(float x, float y, float height) override;
        void SetTitle(StringView title) override;
        bool SetDisplayMode(WindowDisplayMode mode, int32_t width, int32_t height) override;

        /** WM_SETCURSOR(HTCLIENT)で現在のカーソルを再適用する。 */
        void ApplyCurrentCursor() const;


        inline static constexpr wchar_t windowClassName[]{ L"ZenEngineWindow" };

    private:
        WindowsWindow() = default;

        HWND _windowHandle{};      ///< ウィンドウハンドル
        DWORD _windowedStyle{};    ///< Windowed のときのスタイル(ボーダーレスから戻すとき用)
        bool _penActive{ false };  ///< 最後のポインタ入力がペン(接触中)
        float _penPressure{ 1.0f }; ///< ペンの筆圧 0..1(WM_POINTER の pressure / 1024)
		double _scaleFactor{ 1.0 };    ///< DPIスケーリングファクター
        HCURSOR _currentCursor{ ::LoadCursorW(nullptr, IDC_ARROW) }; ///< クライアント領域の現在のカーソル
        CursorShape _currentShape{ CursorShape::Arrow };            ///< 適用済みの形状(変化時のみ::SetCursor)
    };

	using PlatformWindow = WindowsWindow;
}