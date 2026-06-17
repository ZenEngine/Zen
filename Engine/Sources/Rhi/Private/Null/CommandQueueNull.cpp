#include <ZnRhi/Null/CommandQueueNull.h>
#include <ZnCore/Containers/Span.h>

#include <ZnRhi/Null/DeviceNull.h>
#include <ZnRhi/Null/CommandContextNull.h>

namespace zen::rhi
{
	SyncPoint CommandQueueNull::Submit(zen::Span<CommandContextNull* const> contexts)
	{
		// GPU は無いので即時完了。コンテキストはすぐプールへ返す(D3D12 版と同じ契約)。
		for (CommandContextNull* const context : contexts)
		{
			if (context)
			{
				context->Close();
				_device.ReturnContext(context);
			}
		}

		const uint64_t fenceValue{ ++_lastSubmittedFenceValue };
		return SyncPoint{ .queue = _commandQueueType, .fenceValue = fenceValue };
	}
}
