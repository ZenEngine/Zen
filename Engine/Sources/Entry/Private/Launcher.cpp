#include "Launcher.h"

#include <ZnCore/Logging/Log.h>
#include <ZnCore/Misc/CommandLine.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnCore/Modules/ModuleManager.h>
#include <ZnEngine/Commandlet/CommandletHost.h>
#include <ZnEntry/EngineLoop.h>
#include <ZnEditorRuntime/EditorViewportClient.h>
#include <ZnEditorRuntime/EditorLink.h>
#include <ZnFileSystem/FileLogSink.h>
#include <ZnRhi/GpuCapture.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>

namespace zen
{
	namespace
	{
		// ランタイムのログ1件をエディタへ転送する structured sink。ログを出した各スレッド上で同期に呼ばれるため、
		// ここでは EditorLink のキューへ積むだけ(実送信は EditorLink の送信スレッド)。
		void ForwardRuntimeLogToEditor(
			const LogCategoryBase& category,
			const LogLevel level,
			const Utf8StringView message,
			const FormatFieldView* /*fields*/,
			const size_t /*fieldCount*/,
			void* context) noexcept
		{
			IEditorLink* link{ static_cast<IEditorLink*>(context) };
			if (link == nullptr)
			{
				return;
			}
			// 自分自身(EditorLink)のログは転送しない。送信失敗ログ→再転送のフィードバックループを断つ。
			const std::u8string_view name{ category.GetName() != nullptr ? category.GetName() : u8"" };
			if (name == u8"EditorLink")
			{
				return;
			}
			link->SendLog(static_cast<uint8_t>(level), category.GetName(), message.GetData(), message.Len());
		}

		// GPUキャプチャ開始を RHI から受けてエディタへトースト通知する(rhi::SetGpuCaptureNotifier のフック)。
		// severity=1(Success)、リンクをクリックすると .wpix が OS 関連付けアプリ(PIX)で開く。
		void ForwardGpuCaptureToEditor(void* context, StringView filePath, uint32_t /*numFrames*/) noexcept
		{
			IEditorLink* link{ static_cast<IEditorLink*>(context) };
			if (link == nullptr)
			{
				return;
			}
			link->SendNotification(1, u8"GPUキャプチャを保存しました", u8"開く", filePath);
		}
	}

	int32_t MainRun()
	{
		const Path logPath{ PathOps::Combine(Paths::SavedDirectory(), u8"Zen.log") };
		FileLogSink fileLogSink{ logPath };

		if (const std::optional<StringView> commandletName{ CommandLine::Get().GetOptionValue(u8"run") })
		{
			return CommandletHost::Run(*commandletName, CommandLine::Get());
		}

		EngineLoop engineLoop{};
		engineLoop.SetViewportClient(CreateEditorViewportClient());

		ModuleManager& moduleManager{ ModuleManager::Get() };
		if (!moduleManager.LoadModule(u8"Project"))
		{
			return 1;
		}

		engineLoop.PreInit();

		const std::unique_ptr<IEditorLink> editorLink{ CreateEditorLink() };
		engineLoop.SetEditorLink(editorLink.get());
		(void)editorLink->Start(51234);

		// 以降のログをエディタへ転送する(Output Log にランタイムのログが出る)。ファイル出力(FileLogSink=
		// external sink)とは別スロット(structured sink)なので併存する。
		Logger::SetStructuredSink(&ForwardRuntimeLogToEditor, editorLink.get());

		// GPUキャプチャ開始をエディタへトースト通知する(gpu.capture 実行時にパス付きで飛ぶ)。
		rhi::SetGpuCaptureNotifier(&ForwardGpuCaptureToEditor, editorLink.get());

		while (!engineLoop.IsExitRequested())
		{
			engineLoop.Tick();
		}

		rhi::SetGpuCaptureNotifier(nullptr, nullptr); // link 破棄より先に外す(dangling 参照を残さない)。
		Logger::SetStructuredSink(nullptr); // link 破棄より先に外す(dangling 参照を残さない)。
		editorLink->Stop();
		engineLoop.Shutdown();
		moduleManager.UnloadModule(u8"Project");
		return 0;
	}
}
