#pragma once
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
        const char8_t* title{ u8"Zen" };
    };

    /**
     * @brief プラットフォームウィンドウの抽象基底クラス
     *
     * 各プラットフォームはこのクラスを継承して実装する。
     */
    class Window
    {
    public:
        virtual ~Window() noexcept = default;

        /** @brief ウィンドウを画面に表示する */
        virtual void Show() = 0;
    };

}