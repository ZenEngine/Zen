#include <ZnAppCore/Windows/WindowsWindow.h>
#include <string>

namespace zen
{
    std::shared_ptr<WindowsWindow> WindowsWindow::Make()
    {
        return std::shared_ptr<WindowsWindow>(new WindowsWindow());
    }

    bool WindowsWindow::InitializeWindow(const WindowCreateInfo& createInfo, HMODULE hInstance)
    {
        DWORD exStyle{};
        DWORD style{};
        int32_t windowWidth{ createInfo.width };
        int32_t windowHeight{ createInfo.height };

        if (createInfo.resizable)
        {
            // WS_THICKFRAMEとWS_SIZEBOXは同義。
            style |= WS_SIZEBOX | WS_MAXIMIZEBOX;
        }

        style |= WS_CLIPSIBLINGS | WS_CLIPCHILDREN | WS_SYSMENU;
        exStyle |= WS_EX_ACCEPTFILES;

        RECT windowRect
        {
            .left = 0,
            .top = 0,
            .right = createInfo.width,
            .bottom = createInfo.height
        };

        // クライアント領域からウィンドウ領域の設定を計算する。
        ::AdjustWindowRect(&windowRect, style, false);
        windowWidth = windowRect.right - windowRect.left;
        windowHeight = windowRect.bottom - windowRect.top;

        const char* title = reinterpret_cast<const char*>(createInfo.title);
        int titleLength {::MultiByteToWideChar(CP_UTF8, 0, title, -1, nullptr, 0) };
        std::wstring titleStr(titleLength, L'\0');
        ::MultiByteToWideChar(CP_UTF8, 0, title, -1, &titleStr[0], titleLength);

        const HWND windowHandle{ CreateWindowExW(
            exStyle,
            windowClassName,
            titleStr.c_str(),
            style,
            CW_USEDEFAULT,
            CW_USEDEFAULT,
            windowWidth,
            windowHeight,
            nullptr,
            nullptr,
            hInstance,
            nullptr
        ) };

        if (!windowHandle)
        {
            //const auto error{ getLastErrorString() };
            return false;
        }
        _windowHandle = windowHandle;

        ::SetWindowLongPtrW(_windowHandle, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));

        return true;
    }

    void WindowsWindow::Show()
    {
        ::ShowWindow(_windowHandle, SW_SHOW);
    }

    void WindowsWindow::GetClientSize(uint32_t& outWidth, uint32_t& outHeight) const
    {
        RECT clientRect{};
        ::GetClientRect(_windowHandle, &clientRect);
        outWidth = static_cast<uint32_t>(clientRect.right - clientRect.left);
        outHeight = static_cast<uint32_t>(clientRect.bottom - clientRect.top);
    }
}