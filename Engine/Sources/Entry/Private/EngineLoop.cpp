#include <ZnEntry/EngineLoop.h>
#include <ZnRhi/Rhi.h>
#include <ZnUi/UiApplication.h>
#include <ZnUi/UiRenderer.h>
#include <memory>
#include <vector>


// @TODO Remove
#include <ZnUi/Widgets/UiWindow.h>

namespace zen
{
	void EngineLoop::PreInit()
	{
		// Rhiインスタンスを作成します。
		_rhiInstance.reset(rhi::CreateInstance(rhi::ValidationLevel::Full));

		// 利用可能なGPUアダプタをハイパフォーマンス優先で列挙します。
		// アプリレイヤーで用途に応じたGPUを選択できます（HighPerformance / MinimumPower / Unspecified）。
		std::vector<std::unique_ptr<rhi::Adapter>> adapters{};
		if (!_rhiInstance->EnumerateAdapters(rhi::AdapterPreference::HighPerformance, adapters))
		{
			return;
		}

		// 最初のアダプタ（最も優先度が高いGPU）を選択します。
		// アプリ側で GetInfo() を使用してアダプタの情報（名前、VRAMサイズなど）を確認し、
		// 任意のアダプタを選択することができます。
		_selectedAdapter = std::move(adapters[0]);

		// 選択したアダプタからデバイスを作成します。
		if (!_rhiInstance->CreateDevice(_selectedAdapter.get(), &_device))
		{
			return;
		}

		UiApplication::Initialize(std::make_shared<UiRenderer>(_device));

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