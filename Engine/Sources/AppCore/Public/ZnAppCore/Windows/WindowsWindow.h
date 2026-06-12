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

        [[nodiscard]] HWND GetHwnd() const noexcept
        {
            return _windowHandle;
        }

        void Show() override;
        void* GetWindowHandle() const noexcept override
        {
            return _windowHandle;
		}

        void GetClientSize(uint32_t& outWidth, uint32_t& outHeight) const override;


        inline static constexpr wchar_t windowClassName[]{ L"ZenEngineWindow" };

    private:
        WindowsWindow() = default;

        HWND _windowHandle{};      ///< ウィンドウハンドル
		double _scaleFactor{ 1.0 };    ///< DPIスケーリングファクター
    };

	using PlatformWindow = WindowsWindow;
}