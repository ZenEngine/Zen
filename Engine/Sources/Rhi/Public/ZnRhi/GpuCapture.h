#pragma once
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
	[[nodiscard]] bool IsGpuCaptureAvailable();

	/**
	* 次のnumFramesフレーム(Present単位)をキャプチャし、filePath(.wpix)へ保存する。
	* 成功でtrue。利用不可・失敗時はfalse(理由はLogGpuCaptureへログ出力)。
	* コンソールコマンド "gpu.capture [frames] [path]" からも呼べる。
	*/
	bool CaptureNextFrames(StringView filePath, uint32_t numFrames = 1);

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
	bool BeginTimingCapture(StringView filePath);

	/** 進行中のタイミングキャプチャを終了して保存する。成功でtrue。 */
	bool EndTimingCapture();

	/**
	* タイミングキャプチャを開始し、seconds 秒後に自動終了する(別スレッドで End を呼ぶ)。
	* フレーム駆動の hook を要さない簡易版。成功で(開始できたら)true。
	*/
	bool CaptureTimingForSeconds(StringView filePath, double seconds);
}
