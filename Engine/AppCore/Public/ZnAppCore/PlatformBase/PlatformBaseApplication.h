#pragma once
#include <memory>

namespace zen
{
	class PlatformBaseWindow;
	struct WindowCreateInfo;

	class PlatformBaseApplication
	{
	public:
		virtual ~PlatformBaseApplication() = default;

		virtual std::shared_ptr<PlatformBaseWindow> MakeWindow(const WindowCreateInfo& createInfo) = 0;
	};
}