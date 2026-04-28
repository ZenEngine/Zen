#include <ZnUi/UiApplication.h>
#include <ZnUi/Widgets/UiWindow.h>
#include <ZnAppCore/Window.h>
#include <ZnAppCore/Application.h>
#include "UiRenderer.h"
#include <utility>

namespace zen
{
	std::shared_ptr<UiApplication> UiApplication::_instance = nullptr;

	void UiApplication::Create()
	{
		UiApplication::Create(std::move(PlatformApplication::CreateApplication()));
	}

	void UiApplication::Tick()
	{
		DrawWindows();
	}

	void UiApplication::AddWindow(std::shared_ptr<UiWindow> window)
	{
		std::shared_ptr<PlatformBaseWindow> newWindow{ MakeWindow(window) };
		window->Show();
	}

	void UiApplication::Create(std::unique_ptr<PlatformBaseApplication> platformApp)
	{
		_instance = std::make_shared<UiApplication>(std::move(platformApp));
	}

	UiApplication::UiApplication(std::unique_ptr<PlatformBaseApplication> platformApp)
		: _platformApp{ std::move(platformApp) }
	{

	}

	UiApplication::~UiApplication()
	{}

	std::shared_ptr<PlatformBaseWindow> UiApplication::MakeWindow(std::shared_ptr<UiWindow> uiWindow)
	{
		// PlatoformのWindowを作成し、UiWindowと紐づける。
		WindowCreateInfo windowCreateInfo{};
		std::shared_ptr<PlatformBaseWindow> platformWindow = _platformApp->MakeWindow(windowCreateInfo);
		uiWindow->SetPlatformWindow(platformWindow);

		return platformWindow;
	}

	void UiApplication::DrawWindows()
	{
		_renderer->DrawWindows();
	}
}