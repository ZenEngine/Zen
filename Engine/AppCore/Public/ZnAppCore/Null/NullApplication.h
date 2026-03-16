#pragma once
#include <ZnAppCore/Null/NullWindow.h>
#include <memory>
#include <vector>

namespace zen
{
    /**
     * @brief ヘッドレス/非 GUI プラットフォーム向けのフォールバック実装
     */
    class NullApplication
    {
    public:
        static std::unique_ptr<NullApplication> CreateApplication()
        {
            return std::make_unique<NullApplication>();
        }

        void PumpEvents() {}

        [[nodiscard]] bool IsExitRequested() const noexcept { return _exitRequested; }
        void RequestExit() noexcept { _exitRequested = true; }

        Window* MakeWindow([[maybe_unused]] const WindowCreateInfo& createInfo)
        {
            _windows.emplace_back(std::make_unique<NullWindow>());
            return _windows.back().get();
        }

    private:
        bool _exitRequested{ false };
        std::vector<std::unique_ptr<NullWindow>> _windows;
    };

    using PlatformApplication = NullApplication;
}