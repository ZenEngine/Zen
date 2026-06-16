#include <ZnEntry/EngineLoop.h>
#include <ZnCore/Profiling/Profiler.h>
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
		_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Full });

		UiApplication::Initialize(std::make_shared<UiRenderer>(_device.get()));

		// @TODO Remove
		std::shared_ptr<UiWindow> uiWindow{ std::make_shared<UiWindow>() };
		UiApplication::GetInstance()->AddWindow(uiWindow);
	}

	void EngineLoop::Tick()
	{
		if (_device)
		{
			_device->BeginFrame();
		}

		// OSメッセージのポンプと描画処理を実行。
		UiApplication::GetInstance()->Tick();

		if (_device)
		{
			_device->EndFrame();
		}
		ZEN_PROFILE_FRAME_MARK(); // Engine/RHIのフレーム境界をTracyへ通知する。
		++_frameCount;
	}

	bool EngineLoop::IsExitRequested() const
	{
		return UiApplication::GetInstance() && UiApplication::GetInstance()->IsExitRequested();
	}

	void EngineLoop::Shutdown()
	{
		// デバイスより先にUI側(スワップチェーン・リソースプール)を破棄する。
		UiApplication::Shutdown();
		_device.reset();
	}
}
