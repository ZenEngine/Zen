#include <ZnRhi/GpuCapture.h>

#include <ZnCore/Console/Console.h>
#include <ZnCore/DateTime.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnCore/Strings/StringCast.h>
#include <ZnFileSystem/IFileProvider.h>

#include <charconv>
#include <cstdio>
#include <ZnCore/Containers/Span.h>
#include <string>

#if defined(USE_PIX)
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <pix3.h>
#endif

namespace zen
{
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogGpuCapture, Log, All);
	ZEN_DEFINE_LOG_CATEGORY(LogGpuCapture);
}

namespace zen::rhi
{
	bool IsGpuCaptureAvailable()
	{
#if defined(USE_PIX)
		// PIXのGPUキャプチャDLLがロードされているときのみ取得できる
		// (PIXから起動 or ZEN_PIX_ATTACH=1 で CreateDevice 時にロード済み)。
		return ::GetModuleHandleW(L"WinPixGpuCapturer.dll") != nullptr;
#else
		return false;
#endif
	}

	bool CaptureNextFrames([[maybe_unused]] StringView filePath, [[maybe_unused]] uint32_t numFrames)
	{
#if defined(USE_PIX)
		if (!IsGpuCaptureAvailable())
		{
			ZEN_LOG(
				LogGpuCapture,
				Warning,
				u8"GPUキャプチャ不可: WinPixGpuCapturer.dll が未ロード(ZEN_PIX_ATTACH=1 で起動するか、PIXから起動してください)");
			return false;
		}
		if (numFrames == 0)
		{
			numFrames = 1;
		}

		const auto widePath{ zen::StrCast<wchar_t>(filePath) };
		if (!widePath.IsValid())
		{
			ZEN_LOG(LogGpuCapture, Error, u8"PIXキャプチャパスがUTF-8として不正です");
			return false;
		}

		const HRESULT hr{ PIXGpuCaptureNextFrames(widePath.Get(), numFrames) };
		if (FAILED(hr))
		{
			ZEN_LOG(
				LogGpuCapture,
				Error,
				u8"PIXGpuCaptureNextFrames 失敗 (hr=0x{Result:08X})",
				static_cast<unsigned>(hr));
			return false;
		}

		ZEN_LOG(
			LogGpuCapture,
			Display,
			u8"GPUキャプチャ開始: {FrameCount} フレーム -> {Path}",
			numFrames,
			filePath);
		return true;
#else
		ZEN_LOG(LogGpuCapture, Warning, u8"GPUキャプチャ無効: USE_PIX 未定義のビルドです");
		return false;
#endif
	}
}

namespace
{
	// 既定の保存先: Saved/Captures/Zen_YYYYMMDD_HHMMSS.wpix
	[[nodiscard]] zen::String MakeDefaultCapturePath()
	{
		const zen::Path captureDirectory{
			zen::PathOps::Combine(zen::Paths::SavedDirectory(), u8"Captures") };
		zen::IFileProvider::GetPhysicalProvider().MakeDirectoryTree(captureDirectory);

		const zen::DateTime now{ zen::DateTime::Now() };
		char buffer[64]{};
		std::snprintf(buffer, sizeof(buffer), "Zen_%04d%02u%02u_%02u%02u%02u.wpix",
			now.year, now.month, now.day, now.hour, now.minute, now.second);

		return zen::PathOps::Combine(captureDirectory, zen::PathView{ reinterpret_cast<const char8_t*>(buffer) });
	}

	// コンソールコマンド: gpu.capture [frames=1] [path]
	// whole-archiveリンクにより、参照がなくても登録される([[console-system]])。
	zen::ConsoleCommand g_cmdGpuCapture{
		u8"gpu.capture",
		u8"GPUキャプチャを取得(PIX)。 gpu.capture [frames=1] [path.wpix]",
		[](zen::Span<const zen::StringView> args)
		{
			uint32_t frames{ 1 };
			if (!args.empty())
			{
				uint32_t parsed{ 0 };
				const char* first{ zen::AsChar(args[0].data()) };
				const auto result{ std::from_chars(first, first + args[0].size(), parsed) };
				if (result.ec == std::errc{} && parsed > 0)
				{
					frames = parsed;
				}
			}
			const zen::String path{ args.size() >= 2 ? zen::String{ args[1] } : MakeDefaultCapturePath() };
			zen::rhi::CaptureNextFrames(path, frames);
		}
	};
}
