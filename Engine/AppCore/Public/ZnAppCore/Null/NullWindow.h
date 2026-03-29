#pragma once
#include <ZnAppCore/PlatformBase/PlatformBaseWindow.h>

namespace zen
{
    class NullWindow final : public PlatformBaseWindow
    {
    public:
        void Show() override {}
        [[nodiscard]] void* GetNativeWindowHandle() const override { return nullptr; }
        [[nodiscard]] int32_t GetWidth() const override { return 0; }
        [[nodiscard]] int32_t GetHeight() const override { return 0; }
    };

    using PlatformWindow = NullWindow;
}
