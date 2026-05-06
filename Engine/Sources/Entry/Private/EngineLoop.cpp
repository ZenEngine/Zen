#include <ZnEntry/EngineLoop.h>
#include <ZnRhi/Rhi.h>
#include <ZnUi/UiApplication.h>
#include <ZnUi/UiRenderer.h>
#include <memory>


// @TODO Remove
#include <ZnUi/Widgets/UiWindow.h>

namespace zen
{
	EngineLoop::~EngineLoop() = default;

	void EngineLoop::PreInit()
	{
		// Rhiの初期化を行う。
		_instance.reset(rhi::CreateInstance(rhi::ValidationLevel::Full));
		std::vector<TRefCountPtr<rhi::Adapter>> adapters{ _instance->EnumerateAdapters() };
		if (!adapters.empty())
		{
			_device = _instance->CreateDevice(adapters[0].Get());
		}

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