#include <ZnEntry/EngineLoop.h>
#include <ZnRhi/Rhi.h>
#include <ZnUi/UiApplication.h>
#include <memory>

namespace zen
{
	void EngineLoop::PreInit()
	{
		// Rhiの初期化を行う。
		std::unique_ptr<rhi::Instance> instance{ rhi::CreateInstance({}) };
	}

	void EngineLoop::Tick()
	{
		// OSのPumpMessageを実行。

		// 描画処理を実行。
		UiApplication::GetInstance().Tick();

		++_frameCount;


		// EndFrameRenderThread
		// ここで同期しているっぽい？
	}
}