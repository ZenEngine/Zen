#pragma once
#include <ZnAppCore/Window.h>

namespace zen
{
    class NullWindow final : public Window
    {
    public:
        void Show() override {}
    };

}