#include <ZnEntry/EngineLoop.h>
#include <ZnCore/Profiling/Profiler.h>
#include <ZnCore/Misc/CommandLine.h>
#include <ZnRhi/Rhi.h>
#include <ZnUi/UiApplication.h>
#include <ZnUi/UiRenderer.h>
#include <memory>
#include <optional>


// @TODO Remove
#include <ZnUi/Widgets/UiWindow.h>

namespace zen
{
	namespace
	{
		// GPUプロファイラのバックエンドを起動引数から決める(PIXとTracyは排他)。
		//   --attachPIX     → PIX(マーカー)
		//   --trace=...,gpu → Tracy(GPUタイムライン)
		// PIX固有の起動検出(PIXから起動 / ZEN_PIX_ATTACH=1)はRHI側(CreateDevice)が補う。
		[[nodiscard]] rhi::GpuProfilerBackend ResolveGpuProfilerBackend(const CommandLine& commandLine)
		{
			if (commandLine.HasOption(u8"attachPIX"))
			{
				return rhi::GpuProfilerBackend::Pix;
			}

			// --trace=<channels> に "gpu" チャンネルが含まれるか(値はカンマ分割されないため自前で分割)。
			if (const std::optional<StringView> trace{ commandLine.GetOptionValue(u8"trace") })
			{
				const StringView channels{ *trace };
				constexpr StringView target{ u8"gpu" };
				size_t start{ 0 };
				for (size_t i{ 0 }; i <= channels.size(); ++i)
				{
					if (i == channels.size() || channels.data()[i] == u8',')
					{
						if (i - start == target.size())
						{
							bool equal{ true };
							for (size_t k{ 0 }; k < target.size(); ++k)
							{
								if (channels.data()[start + k] != target.data()[k]) { equal = false; break; }
							}
							if (equal) { return rhi::GpuProfilerBackend::Tracy; }
						}
						start = i + 1;
					}
				}
			}

			return rhi::GpuProfilerBackend::None;
		}
	}

	EngineLoop::~EngineLoop() = default;

	void EngineLoop::PreInit()
	{
		// Rhiの初期化を行う。GPUプロファイラのバックエンドは起動引数から決めてDeviceDescで渡す。
		_device = rhi::CreateDevice(rhi::DeviceDesc{
			.validationLevel = rhi::ValidationLevel::Full,
			.gpuProfilerBackend = ResolveGpuProfilerBackend(CommandLine::Get()) });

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
