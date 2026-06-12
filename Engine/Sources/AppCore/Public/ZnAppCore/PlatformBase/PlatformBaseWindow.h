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

        /** クライアント領域のサイズ(物理ピクセル)を取得する。 */
        virtual void GetClientSize(uint32_t& outWidth, uint32_t& outHeight) const = 0;
        //TMulticastDelegate<uint32_t, uint32_t> onWindowResized{};
    };
}