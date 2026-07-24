#include <ZnCore/Strings/String.h>
#include <ZnCore/Misc/Path.h>
#include <ZnRhi/GpuCapture.h>

#include <ZnCore/Console/Console.h>
#include <ZnCore/DateTime.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnCore/Strings/StringCast.h>
#include <ZnFileSystem/IFileProvider.h>

#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <system_error>
#include <thread>
#include <ZnCore/Containers/Span.h>
#include <string>

#if defined(USE_PIX)
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <pix3.h>
#endif

namespace zen
{
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogGpuCapture, Info, All);
	ZEN_DEFINE_LOG_CATEGORY(LogGpuCapture);
}

namespace zen::rhi
{
	namespace
	{
		// GPUキャプチャ開始通知フック(合成ルートで設定)。ゲームスレッドからのみ触る前提でロックなし。
		GpuCaptureNotifier g_captureNotifier{ nullptr };
		void* g_captureNotifierUser{ nullptr };
	}

	void SetGpuCaptureNotifier(GpuCaptureNotifier notifier, void* user)
	{
		g_captureNotifier = notifier;
		g_captureNotifierUser = user;
	}

	bool IsGpuCaptureAvailable()
	{
#if defined(USE_PIX)
		// PIXのGPUキャプチャDLLがロードされているときのみ取得できる
		// (--attachPIX で起動 or PIXから起動 で CreateDevice 時にロード済み)。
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
				u8"GPUキャプチャ不可: WinPixGpuCapturer.dll が未ロード(--attachPIX を付けて起動するか、PIXから起動してください)");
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
			Info,
			u8"GPUキャプチャ開始: {FrameCount} フレーム(保存先: {Path})",
			numFrames,
			filePath);

		// 上位(エディタ通知など)へ知らせる。設定されていなければ何もしない。
		if (g_captureNotifier != nullptr)
		{
			g_captureNotifier(g_captureNotifierUser, filePath, numFrames);
		}
		return true;
#else
		ZEN_LOG(LogGpuCapture, Warning, u8"GPUキャプチャ無効: USE_PIX 未定義のビルドです");
		return false;
#endif
	}

	// ===== Timing Capture =====

#if defined(USE_PIX)
	namespace
	{
		// WinPixTimingCapturer は一度ロードすれば良い。進行中フラグで二重 Begin / 未 Begin End を防ぐ。
		std::atomic<bool> g_timingCaptureActive{ false };
		// 進行中キャプチャの保存先(End 時にコンソールへ出すため保持。Begin→End は逐次なので単純保持でよい)。
		zen::String g_timingCapturePath{};

		[[nodiscard]] bool EnsureTimingCapturerLoaded()
		{
			// GPU キャプチャ用 DLL が既にロードされていると併用不可。
			if (::GetModuleHandleW(L"WinPixGpuCapturer.dll") != nullptr)
			{
				ZEN_LOG(LogGpuCapture, Error,
					u8"タイミングキャプチャ不可: WinPixGpuCapturer がロード済み(GPU/Timing は併用不可)。PIX アタッチ無しで起動してください");
				return false;
			}
			if (::GetModuleHandleW(L"WinPixTimingCapturer.dll") != nullptr)
			{
				return true; // 既にロード済み
			}
			if (PIXLoadLatestWinPixTimingCapturerLibrary() == nullptr)
			{
				ZEN_LOG(LogGpuCapture, Error,
					u8"タイミングキャプチャ不可: WinPixTimingCapturer.dll をロードできません(PIX 本体がインストールされているか確認)");
				return false;
			}
			return true;
		}
	}
#endif

	bool BeginTimingCapture([[maybe_unused]] StringView filePath)
	{
#if defined(USE_PIX)
		if (g_timingCaptureActive.load())
		{
			ZEN_LOG(LogGpuCapture, Warning, u8"タイミングキャプチャは既に進行中です");
			return false;
		}
		if (!EnsureTimingCapturerLoaded())
		{
			return false;
		}

		const auto widePath{ zen::StrCast<wchar_t>(filePath) };
		if (!widePath.IsValid())
		{
			ZEN_LOG(LogGpuCapture, Error, u8"PIXキャプチャパスがUTF-8として不正です");
			return false;
		}

		PIXCaptureParameters params{};
		params.TimingCaptureParameters.FileName = widePath.Get();
		params.TimingCaptureParameters.MaximumToolingMemorySizeMb = 4096;
		params.TimingCaptureParameters.CaptureStorage = PIXCaptureParameters::Memory;
		params.TimingCaptureParameters.CaptureGpuTiming = TRUE;   // GPU タイムライン(ZEN_GPU_EVENT の区間)も含める
		params.TimingCaptureParameters.CaptureCallstacks = TRUE;  // CPU サンプルにコールスタックを付ける
		params.TimingCaptureParameters.CaptureCpuSamples = TRUE;
		params.TimingCaptureParameters.CpuSamplesPerSecond = 4000u;

		const HRESULT hr{ PIXBeginCapture(PIX_CAPTURE_TIMING, &params) };
		if (FAILED(hr))
		{
			ZEN_LOG(LogGpuCapture, Error, u8"PIXBeginCapture(TIMING) 失敗 (hr=0x{Result:08X})", static_cast<unsigned>(hr));
			return false;
		}
		g_timingCaptureActive.store(true);
		g_timingCapturePath = zen::String{ filePath };
		ZEN_LOG(LogGpuCapture, Info, u8"タイミングキャプチャ開始(保存先: {Path})", filePath);
		return true;
#else
		ZEN_LOG(LogGpuCapture, Warning, u8"タイミングキャプチャ無効: USE_PIX 未定義のビルドです");
		return false;
#endif
	}

	bool EndTimingCapture()
	{
#if defined(USE_PIX)
		if (!g_timingCaptureActive.exchange(false))
		{
			ZEN_LOG(LogGpuCapture, Warning, u8"タイミングキャプチャは開始されていません");
			return false;
		}
		const HRESULT hr{ PIXEndCapture(FALSE) };
		if (FAILED(hr))
		{
			ZEN_LOG(LogGpuCapture, Error, u8"PIXEndCapture 失敗 (hr=0x{Result:08X})", static_cast<unsigned>(hr));
			return false;
		}
		ZEN_LOG(LogGpuCapture, Info, u8"タイミングキャプチャを保存しました: {Path}", zen::StringView{ g_timingCapturePath });
		return true;
#else
		return false;
#endif
	}

	bool CaptureTimingForSeconds([[maybe_unused]] StringView filePath, [[maybe_unused]] double seconds)
	{
#if defined(USE_PIX)
		if (!BeginTimingCapture(filePath))
		{
			return false;
		}
		if (seconds <= 0.0)
		{
			seconds = 5.0;
		}
		// フレーム駆動 hook を要さないよう、別スレッドで指定秒後に End を呼ぶ(dev 用途)。
		std::thread{ [seconds]()
		{
			std::this_thread::sleep_for(std::chrono::duration<double>{ seconds });
			zen::rhi::EndTimingCapture();
		} }.detach();
		return true;
#else
		ZEN_LOG(LogGpuCapture, Warning, u8"タイミングキャプチャ無効: USE_PIX 未定義のビルドです");
		return false;
#endif
	}
}

namespace
{
	// 既定の保存先: <Project>/Saved/Captures/Zen_YYYYMMDD_HHMMSS.wpix
	// エンジン側ではなくプロジェクト側の Saved に出す(UE の ProjectSaved 相当)。
	[[nodiscard]] zen::String MakeDefaultCapturePath()
	{
		const zen::Path captureDirectory{
			zen::PathOps::Combine(zen::Paths::ProjectSavedDirectory(), u8"Captures") };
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

	// コンソールコマンド: timing.capture [seconds=5] [path] — CPU+GPU のタイミングキャプチャを seconds 秒取る。
	zen::ConsoleCommand g_cmdTimingCapture{
		u8"timing.capture",
		u8"CPU+GPU タイミングキャプチャを取得(PIX)。 timing.capture [seconds=5] [path.wpix]",
		[](zen::Span<const zen::StringView> args)
		{
			double seconds{ 5.0 };
			if (!args.empty())
			{
				double parsed{ 0.0 };
				const char* first{ zen::AsChar(args[0].data()) };
				const auto result{ std::from_chars(first, first + args[0].size(), parsed) };
				if (result.ec == std::errc{} && parsed > 0.0)
				{
					seconds = parsed;
				}
			}
			const zen::String path{ args.size() >= 2 ? zen::String{ args[1] } : MakeDefaultCapturePath() };
			zen::rhi::CaptureTimingForSeconds(path, seconds);
		}
	};

	// 手動制御: timing.begin [path] / timing.end。長い区間を任意に囲みたいとき用。
	zen::ConsoleCommand g_cmdTimingBegin{
		u8"timing.begin",
		u8"タイミングキャプチャ開始(PIX)。 timing.begin [path.wpix]。timing.end で終了",
		[](zen::Span<const zen::StringView> args)
		{
			const zen::String path{ !args.empty() ? zen::String{ args[0] } : MakeDefaultCapturePath() };
			zen::rhi::BeginTimingCapture(path);
		}
	};

	zen::ConsoleCommand g_cmdTimingEnd{
		u8"timing.end",
		u8"進行中のタイミングキャプチャを終了して保存(PIX)。",
		[](zen::Span<const zen::StringView>)
		{
			zen::rhi::EndTimingCapture();
		}
	};
}
