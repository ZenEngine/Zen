#include <ZnEntry/EngineLoop.h>
#include <ZnRhi/Rhi.h>
#include <memory>

namespace zen
{
	void EngineLoop::PreInit()
	{
		// Rhiの初期化を行う。
		std::unique_ptr<IInstance> instance{ CreateInstance({}) };
	}

	void EngineLoop::Tick()
	{
		// OSのPumpMessageを実行。

		// 描画処理を実行。
	}
}