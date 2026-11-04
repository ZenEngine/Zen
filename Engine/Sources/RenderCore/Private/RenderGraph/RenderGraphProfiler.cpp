#include <ZnRenderCore/RenderGraph/RenderGraphProfiler.h>
#include <mutex>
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
		_latestGpuFrameMs = 0.0;
		uint64_t frameMinTicks{ ~0ull }; // グラフィックスキューの最初/最後のタイムスタンプ(壁時計スパン用)
		uint64_t frameMaxTicks{ 0 };
		uint64_t graphicsFrequency{ 0 };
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
			const uint64_t beginTicks{ timestamps[range.beginTimestamp] };
			const uint64_t endTicks{ timestamps[range.endTimestamp] };
			_latestTimings.push_back(PassTiming
				{
					.passName = range.passName,
					.queue = range.queue,
					.milliseconds = static_cast<double>(endTicks - beginTicks) * 1000.0 / static_cast<double>(frequency)
				});

			// 壁時計スパンは同一キュー内でのみ比較可能(異キューはエポックが違う)。
			if (range.queue == rhi::CommandQueueType::Graphics)
			{
				frameMinTicks = (beginTicks < frameMinTicks) ? beginTicks : frameMinTicks;
				frameMaxTicks = (endTicks > frameMaxTicks) ? endTicks : frameMaxTicks;
				graphicsFrequency = frequency;
			}
		}
		// 開始・終了の時刻(グラフィックスキューの先頭からの ms。キューごとの周波数で換算)。
		if (frameMinTicks != ~0ull)
		{
			size_t timingIndex{ 0 };
			for (const PassRange& range : completedRanges)
			{
				if (range.beginTimestamp >= timestamps.size() || range.endTimestamp >= timestamps.size())
				{
					continue;
				}
				const uint64_t frequency{ _device.GetTimestampFrequency(range.queue) };
				if (frequency == 0 || timingIndex >= _latestTimings.size())
				{
					continue;
				}
				const double toMs{ 1000.0 / static_cast<double>(frequency) };
				PassTiming& timing{ _latestTimings[timingIndex++] };
				timing.beginMs = (static_cast<double>(timestamps[range.beginTimestamp]) - static_cast<double>(frameMinTicks)) * toMs;
				timing.endMs = (static_cast<double>(timestamps[range.endTimestamp]) - static_cast<double>(frameMinTicks)) * toMs;
			}
		}
		if (graphicsFrequency != 0 && frameMaxTicks > frameMinTicks)
		{
			_latestGpuFrameMs = static_cast<double>(frameMaxTicks - frameMinTicks) * 1000.0
				/ static_cast<double>(graphicsFrequency);
		}

		completedRanges.clear();
	}

	void RenderGraphProfiler::RecordPassRange(const char8_t* passName, rhi::CommandQueueType queue, uint32_t beginTimestamp, uint32_t endTimestamp)
	{
		// 並列コマンド記録中は複数スレッドから呼ばれる(頻度=パス数/フレームなので mutex で十分)。
		std::lock_guard lock{ _recordMutex };
		_ringRanges[_ringIndex].push_back(PassRange
			{
				.passName = passName ? String{ passName } : String{},
				.queue = queue,
				.beginTimestamp = beginTimestamp,
				.endTimestamp = endTimestamp
			});
	}
}
