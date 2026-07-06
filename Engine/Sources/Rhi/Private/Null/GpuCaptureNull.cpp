#include <ZnRhi/GpuCapture.h>

namespace zen::rhi
{
	// Null バックエンドには GPU キャプチャ(PIX)が存在しない。常に利用不可。
	bool IsGpuCaptureAvailable()
	{
		return false;
	}

	bool CaptureNextFrames(StringView /*filePath*/, uint32_t /*numFrames*/)
	{
		return false;
	}

	// Null では GPU キャプチャが起きないので通知フックは保持だけして呼ばれない。
	void SetGpuCaptureNotifier(GpuCaptureNotifier /*notifier*/, void* /*user*/)
	{
	}
}
