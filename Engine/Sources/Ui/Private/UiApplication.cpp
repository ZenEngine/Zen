#include <ZnUi/UiApplication.h>
#include <ZnUi/Widgets/UiWindow.h>
#include <ZnUi/UiRenderer.h>
#include <ZnAppCore/Window.h>
#include <ZnAppCore/Application.h>
#include <utility>

namespace zen
{
	std::shared_ptr<UiApplication> UiApplication::_instance = nullptr;


	void UiApplication::Initialize(const std::shared_ptr<UiRenderer>& renderer)
	{
		UiApplication::Create(std::move(PlatformApplication::CreateApplication()));
		_instance->_renderer = renderer;
	}

	void UiApplication::Tick()
	{
		DrawWindows();
	}

	void UiApplication::AddWindow(std::shared_ptr<UiWindow> window)
	{
		_windows.emplace_back(window);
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
		// @TODO Must: DPIスケーリングを考慮する。
		// PlatformWindow側は物理スケール。UiWindowは論理スケール。DPIスケーリングを考慮して、UiWindowのサイズを物理スケールに変換する。
		// PlatoformのWindowを作成し、UiWindowと紐づける。
		const WindowCreateInfo windowCreateInfo
		{
		};

		std::shared_ptr<PlatformBaseWindow> platformWindow = _platformApp->MakeWindow(windowCreateInfo);
		uiWindow->SetPlatformWindow(platformWindow);

		return platformWindow;
	}

	void UiApplication::DrawWindows()
	{
		// @TODO: 複数ウィンドウに対応する。
		_renderer->DrawWindows(_windows[0].get());
	}
}