#pragma once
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
		virtual void* GetWindowHandle() const noexcept = 0;
        //TMulticastDelegate<uint32_t, uint32_t> onWindowResized{};
    };
}