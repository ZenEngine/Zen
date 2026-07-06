#pragma once
#include <ZnRhi/RhiApi.h>
#include <ZnCore/Strings/String.h>
#include <cstdint>

namespace zen::rhi
{
	/**
	* GPUキャプチャ(PIX)連携。
	*
	* プログラム的にGPUキャプチャを発行する薄いラッパー。バックエンド非依存のフリー関数で、
	* D3D12実装はPIX(WinPixGpuCapturer)を使う。キャプチャはプロセスグローバルなので
	* Deviceに紐付けない。
	*
	* 利用には WinPixGpuCapturer.dll のロードが必要(--attachPIX を付けて起動する、または PIX から起動する)。
	*/

	/** GPUキャプチャが利用可能か(WinPixGpuCapturer.dllがロード済みか)。 */
	[[nodiscard]] ZNRHI_API bool IsGpuCaptureAvailable();

	/**
	* 次のnumFramesフレーム(Present単位)をキャプチャし、filePath(.wpix)へ保存する。
	* 成功でtrue。利用不可・失敗時はfalse(理由はLogGpuCaptureへログ出力)。
	* コンソールコマンド "gpu.capture [frames] [path]" からも呼べる。
	*/
	ZNRHI_API bool CaptureNextFrames(StringView filePath, uint32_t numFrames = 1);

	/**
	* GPUキャプチャ開始を上位へ知らせる任意フック(エディタへのトースト通知など)。低レベル層なので
	* 単純な関数ポインタで受ける(RHIをエディタ層に依存させない・結線は合成ルート=Launcher)。
	* CaptureNextFrames がキャプチャを開始できたときに、保存先パスとフレーム数で呼ばれる
	* (呼び出しスレッドは呼び出し元=通常ゲームスレッド。filePath は呼び出し中のみ有効なので実装側で複製すること)。
	*/
	using GpuCaptureNotifier = void (*)(void* user, StringView filePath, uint32_t numFrames);

	/** GPUキャプチャ開始通知のフックを設定する(nullで解除)。 */
	ZNRHI_API void SetGpuCaptureNotifier(GpuCaptureNotifier notifier, void* user);

	// ===== Timing Capture(CPU + GPU タイムライン)=====
	//
	// GPU キャプチャ(上)と違い、CPU スレッドの区間(Profiler の PIX バックエンド)と GPU 区間を
	// 1 つの .wpix に収める「タイミングキャプチャ」。WinPixTimingCapturer を使う。
	//
	// 重要な制約:
	//   - WinPixGpuCapturer と WinPixTimingCapturer は同一プロセスで併用不可。
	//     GPU キャプチャ用に起動(--attachPIX / PIXから起動)しているとタイミングキャプチャは失敗する。
	//     タイミングキャプチャを取る実行では PIX アタッチせずに起動すること。
	//   - CPU 区間を出すには PIX プロファイラバックエンド(ZEN_PROFILE_BACKEND_PIX)でビルドすること。
	//   - PIX 本体のインストールが必要(WinPixTimingCapturer.dll をそこからロードする)。

	/** タイミングキャプチャを開始する。filePath(.wpix)へ保存予定。成功でtrue。 */
	ZNRHI_API bool BeginTimingCapture(StringView filePath);

	/** 進行中のタイミングキャプチャを終了して保存する。成功でtrue。 */
	ZNRHI_API bool EndTimingCapture();

	/**
	* タイミングキャプチャを開始し、seconds 秒後に自動終了する(別スレッドで End を呼ぶ)。
	* フレーム駆動の hook を要さない簡易版。成功で(開始できたら)true。
	*/
	ZNRHI_API bool CaptureTimingForSeconds(StringView filePath, double seconds);
}
