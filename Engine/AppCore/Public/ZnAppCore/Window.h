#pragma once
//#include <ZenCore/Delegate/Delegate.hpp>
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
        const char8_t* title{ };
    };

    class Window
    {
    public:
        virtual ~Window() noexcept = default;

        //TMulticastDelegate<uint32_t, uint32_t> onWindowResized{};
    };


}