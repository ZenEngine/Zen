#pragma once
#include <ZnAppCore/AppCoreApi.h>
#include <cstdint>
#include <memory>
#include <ZnAppCore/PlatformBase/InputTypes.h>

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

    class IWindowEventListener;

    class ZNAPPCORE_API PlatformBaseWindow
    {
    public:
        virtual ~PlatformBaseWindow() noexcept = default;

        virtual void Show() = 0;
		virtual void* GetWindowHandle() const noexcept = 0;

        /** クライアント領域のサイズ(物理ピクセル)を取得する。 */
        virtual void GetClientSize(uint32_t& outWidth, uint32_t& outHeight) const = 0;

        /** このウィンドウが乗るモニタのDPIスケール(96dpi=1.0、150%=1.5)。 */
        [[nodiscard]] virtual float GetDpiScale() const = 0;

        /** クライアント領域のカーソル形状を設定する(WM_SETCURSOR等で再適用される)。 */
        virtual void SetCursorShape(CursorShape shape) = 0;

        /** イベントリスナーを登録する(所有しない)。解除はnullptrを渡す。 */
        void SetEventListener(IWindowEventListener* listener) noexcept { _eventListener = listener; }
        [[nodiscard]] IWindowEventListener* GetEventListener() const noexcept { return _eventListener; }

    protected:
        IWindowEventListener* _eventListener{ nullptr };
    };
}