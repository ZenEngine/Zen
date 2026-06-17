#include <ZnAppCore/Linux/LinuxApplication.h>

namespace zen
{
	std::shared_ptr<LinuxWindow> LinuxWindow::Make()
	{
		return std::shared_ptr<LinuxWindow>(new LinuxWindow());
	}

	bool LinuxWindow::InitializeWindow(const WindowCreateInfo& createInfo)
	{
		_width = static_cast<uint32_t>(createInfo.width > 0 ? createInfo.width : 1);
		_height = static_cast<uint32_t>(createInfo.height > 0 ? createInfo.height : 1);
		return true;
	}

	std::unique_ptr<LinuxApplication> LinuxApplication::CreateApplication()
	{
		return std::unique_ptr<LinuxApplication>(new LinuxApplication());
	}

	std::shared_ptr<PlatformBaseWindow> LinuxApplication::MakeWindow(const WindowCreateInfo& createInfo)
	{
		std::shared_ptr<LinuxWindow> window{ LinuxWindow::Make() };
		window->InitializeWindow(createInfo);
		return window;
	}
}
