#include <ZnAppCore/Windows/WindowsWindow.h>
#include <ZnCore/Strings/StringCast.h>

#include <imm.h>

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

        const TStringCast<wchar_t> title{ StrCast<wchar_t>(createInfo.title) };

        // 埋め込み時は画面外に生成する(トップレベルで一瞬既定位置に出てから SetParent される
        // フラッシュを防ぐ)。画面外でも可視なので MainWindowHandle での発見・埋め込みは成立する。
        const int32_t posX{ createInfo.offscreen ? -32000 : static_cast<int32_t>(CW_USEDEFAULT) };
        const int32_t posY{ createInfo.offscreen ? -32000 : static_cast<int32_t>(CW_USEDEFAULT) };

        const HWND windowHandle{ CreateWindowExW(
            exStyle,
            windowClassName,
            title.Get(),
            style,
            posX,
            posY,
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

    void WindowsWindow::Hide()
    {
        ::ShowWindow(_windowHandle, SW_HIDE);
    }

    bool WindowsWindow::IsVisibleOnScreen() const
    {
        // IsWindowVisible は親チェーンの WS_VISIBLE も見る=埋め込み先(エディタのタブ切替等)が
        // 隠した場合も false。最小化は WS_VISIBLE のままなので true(従来挙動を変えない)。
        return _windowHandle != nullptr && ::IsWindowVisible(_windowHandle) != FALSE;
    }

    void WindowsWindow::GetClientSize(uint32_t& outWidth, uint32_t& outHeight) const
    {
        RECT clientRect{};
        ::GetClientRect(_windowHandle, &clientRect);
        outWidth = static_cast<uint32_t>(clientRect.right - clientRect.left);
        outHeight = static_cast<uint32_t>(clientRect.bottom - clientRect.top);
    }

    float WindowsWindow::GetDpiScale() const
    {
        // プロセスはPer-Monitor-V2 DPI対応(Entry)。ウィンドウのモニタDPIを返す。
        return static_cast<float>(::GetDpiForWindow(_windowHandle)) / 96.0f;
    }

    void WindowsWindow::SetCursorShape(CursorShape shape)
    {
        // 形状が変わらないなら::SetCursorを呼ばない。毎フレーム無条件に呼ぶと、
        // 非クライアント(ボーダー)のリサイズカーソルをDefWindowProcと取り合ってチラつく。
        if (shape == _currentShape)
        {
            return;
        }
        _currentShape = shape;

        // IDCカーソルはOS共有(破棄不要)。同じものは再ロードしても安価。
        const wchar_t* idc{ IDC_ARROW };
        switch (shape)
        {
        case CursorShape::Arrow:      idc = IDC_ARROW; break;
        case CursorShape::TextInput:  idc = IDC_IBEAM; break;
        case CursorShape::ResizeAll:  idc = IDC_SIZEALL; break;
        case CursorShape::ResizeNS:   idc = IDC_SIZENS; break;
        case CursorShape::ResizeEW:   idc = IDC_SIZEWE; break;
        case CursorShape::ResizeNESW: idc = IDC_SIZENESW; break;
        case CursorShape::ResizeNWSE: idc = IDC_SIZENWSE; break;
        case CursorShape::Hand:       idc = IDC_HAND; break;
        case CursorShape::NotAllowed: idc = IDC_NO; break;
        case CursorShape::None:       idc = nullptr; break;
        }

        _currentCursor = idc ? ::LoadCursorW(nullptr, idc) : nullptr;
        ::SetCursor(_currentCursor);
    }

    void WindowsWindow::ApplyCurrentCursor() const
    {
        ::SetCursor(_currentCursor);
    }

    void WindowsWindow::SetTitle(const StringView title)
    {
        const TStringCast<wchar_t> wide{ StrCast<wchar_t>(std::basic_string_view<char8_t>{ title.GetData(), title.Len() }) };
        ::SetWindowTextW(_windowHandle, wide.Get());
    }

    void WindowsWindow::SetImeCompositionPosition(const float x, const float y, const float height)
    {
        const HIMC context{ ::ImmGetContext(_windowHandle) };
        if (context == nullptr)
        {
            return;
        }
        const LONG left{ static_cast<LONG>(x) };
        const LONG top{ static_cast<LONG>(y) };
        const LONG bottom{ static_cast<LONG>(y + height) };
        // 合成窓(リスナー所有時は出ない)と候補窓をキャレット直下に置く。候補窓はキャレット行を避ける。
        COMPOSITIONFORM composition{};
        composition.dwStyle = CFS_POINT;
        composition.ptCurrentPos = POINT{ left, top };
        ::ImmSetCompositionWindow(context, &composition);
        CANDIDATEFORM candidate{};
        candidate.dwIndex = 0;
        candidate.dwStyle = CFS_EXCLUDE;
        candidate.ptCurrentPos = POINT{ left, bottom };
        candidate.rcArea = RECT{ left, top, left + 1, bottom };
        ::ImmSetCandidateWindow(context, &candidate);
        ::ImmReleaseContext(_windowHandle, context);
    }
}
