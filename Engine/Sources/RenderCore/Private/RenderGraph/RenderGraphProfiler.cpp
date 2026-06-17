#include <ZnRenderCore/RenderGraph/RenderGraphProfiler.h>
#include <ZnCore/Containers/Span.h>
#include <ZnRhi/Rhi.h>

namespace zen
{
	RenderGraphProfiler::RenderGraphProfiler(rhi::Device& device)
		: _device{ device }
	{
	}

	void RenderGraphProfiler::BeginFrame()
	{
		++_frameCount;
		_ringIndex = static_cast<uint32_t>(_frameCount % rhi::MaxFramesInFlight);

		// このリングスロットに残っている範囲情報はMaxFramesInFlight前のフレームのもの。
		// Device側で対応するタイムスタンプが読み取り可能になっている。
		std::vector<PassRange>& completedRanges{ _ringRanges[_ringIndex] };
		const zen::Span<const uint64_t> timestamps{ _device.GetCompletedTimestamps() };

		_latestTimings.clear();
		for (const PassRange& range : completedRanges)
		{
			if (range.beginTimestamp >= timestamps.size() || range.endTimestamp >= timestamps.size())
			{
				continue;
			}
			const uint64_t frequency{ _device.GetTimestampFrequency(range.queue) };
			if (frequency == 0)
			{
				continue;
			}
			const uint64_t deltaTicks{ timestamps[range.endTimestamp] - timestamps[range.beginTimestamp] };
			_latestTimings.push_back(PassTiming
				{
					.passName = range.passName,
					.queue = range.queue,
					.milliseconds = static_cast<double>(deltaTicks) * 1000.0 / static_cast<double>(frequency)
				});
		}

		completedRanges.clear();
	}

	void RenderGraphProfiler::RecordPassRange(const char8_t* passName, rhi::CommandQueueType queue, uint32_t beginTimestamp, uint32_t endTimestamp)
	{
		_ringRanges[_ringIndex].push_back(PassRange
			{
				.passName = passName ? String{ passName } : String{},
				.queue = queue,
				.beginTimestamp = beginTimestamp,
				.endTimestamp = endTimestamp
			});
	}
}
