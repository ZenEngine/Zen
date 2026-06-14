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
	* 利用には WinPixGpuCapturer.dll のロードが必要(PIXから起動する、または環境変数
	* ZEN_PIX_ATTACH=1 で起動してアタッチ可能にする)。
	*/

	/** GPUキャプチャが利用可能か(WinPixGpuCapturer.dllがロード済みか)。 */
	[[nodiscard]] bool IsGpuCaptureAvailable();

	/**
	* 次のnumFramesフレーム(Present単位)をキャプチャし、filePath(.wpix)へ保存する。
	* 成功でtrue。利用不可・失敗時はfalse(理由はLogGpuCaptureへログ出力)。
	* コンソールコマンド "gpu.capture [frames] [path]" からも呼べる。
	*/
	bool CaptureNextFrames(StringView filePath, uint32_t numFrames = 1);
}
