#pragma once
#include <ZnAppCore/PlatformBase/PlatformBaseWindow.h>
#include <Windows.h>

namespace zen
{
    class WindowsWindow final : public PlatformBaseWindow
    {
    public:
        static std::shared_ptr<WindowsWindow> Make();

        bool InitializeWindow(const WindowCreateInfo& createInfo, HMODULE hInstance);

        [[nodiscard]] HWND GetHwnd() const noexcept { return _windowHandle; }

        // ~PlatformBaseWindow
        void Show() override;
        [[nodiscard]] void* GetNativeWindowHandle() const override { return _windowHandle; }
        [[nodiscard]] int32_t GetWidth() const override { return _width; }
        [[nodiscard]] int32_t GetHeight() const override { return _height; }
        // ~PlatformBaseWindow

        inline static constexpr wchar_t windowClassName[]{ L"ZenEngineWindow" };
    private:
        WindowsWindow() = default;

        HWND _windowHandle{};      ///< ウィンドウハンドル
        int32_t _width{ 1280 };
        int32_t _height{ 720 };
    };

	using PlatformWindow = WindowsWindow;
}