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
}
