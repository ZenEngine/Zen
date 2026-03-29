﻿#pragma once
#include <memory>
#include <cstdint>

namespace zen
{
    /**
    * @brief ウィンドウ生成時のパラメータ
    */
    struct WindowCreateInfo final
    {
        int32_t width{ 1280 };
        int32_t height{ 720 };
        bool resizable{ true };
        bool maximized{ false };
        const char8_t* title{ u8"Untitled" };
    };

    class PlatformBaseWindow
    {
    public:
        virtual ~PlatformBaseWindow() noexcept = default;

        virtual void Show() = 0;

        /// OS ネイティブのウィンドウハンドルを返します（Windows: HWND, macOS: NSWindow* など）。
        [[nodiscard]] virtual void* GetNativeWindowHandle() const = 0;
        [[nodiscard]] virtual int32_t GetWidth() const = 0;
        [[nodiscard]] virtual int32_t GetHeight() const = 0;

        //TMulticastDelegate<uint32_t, uint32_t> onWindowResized{};
    };
}