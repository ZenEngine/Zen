#pragma once
#include <memory>
#include <vector>

namespace zen
{
    class Window;
    class WindowsWindow;
    struct WindowCreateInfo;

    /**
     * @brief Windows プラットフォームのアプリケーション管理クラス
     *
     * OS レベルのイベント処理（メッセージポンプ）とウィンドウのライフサイクルを管理する。
     * メインループからは PumpEvents() を毎フレーム呼び出し、IsExitRequested() で
     * ループ終了判定を行う（UE の FWindowsApplication / Godot の OS に相当）。
     */
    class WindowsApplication
    {
    public:
        static std::unique_ptr<WindowsApplication> CreateApplication();

        /**
         * @brief OS のメッセージキューを処理する。毎フレーム呼び出すこと。
         *
         * WM_QUIT を受信した場合は内部フラグを立て、以降 IsExitRequested() が true を返す。
         */
        void PumpEvents();

        /** @brief アプリケーションの終了が要求されているかどうかを返す */
        [[nodiscard]] bool IsExitRequested() const noexcept { return _exitRequested; }

        /** @brief アプリケーションの終了を要求する */
        void RequestExit() noexcept { _exitRequested = true; }

        /**
         * @brief 新しいウィンドウを生成して返す。
         *
         * 生成されたウィンドウはアプリケーションが所有する。
         * @return 生成に成功した場合はウィンドウへの非所有ポインタ、失敗した場合は nullptr
         */
        Window* MakeWindow(const WindowCreateInfo& createInfo);

    private:
        bool _exitRequested{ false };
        std::vector<std::unique_ptr<WindowsWindow>> _windows;
    };

    using PlatformApplication = WindowsApplication;
}