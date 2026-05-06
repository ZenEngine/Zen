#include <ZnEntry/EngineLoop.h>
#include <ZnRhi/Rhi.h>
#include <ZnUi/UiApplication.h>
#include <ZnUi/UiRenderer.h>
#include <memory>


// @TODO Remove
#include <ZnUi/Widgets/UiWindow.h>

namespace zen
{
	void EngineLoop::PreInit()
	{
		// Rhiの初期化を行う。
		std::unique_ptr<rhi::Instance> instance{ rhi::CreateInstance(rhi::ValidationLevel::Full) };
		_device = instance->CreateDevice();
		UiApplication::Initialize(std::make_shared<UiRenderer>(_device.Get()));

		// @TODO Remove
		std::shared_ptr<UiWindow> uiWindow{ std::make_shared<UiWindow>() };
		UiApplication::GetInstance()->AddWindow(uiWindow);
	}

	void EngineLoop::Tick()
	{
		// OSのPumpMessageを実行。

		// 描画処理を実行。
		UiApplication::GetInstance()->Tick();

		++_frameCount;


		// EndFrameRenderThread
		// ここで同期しているっぽい？
	}
}