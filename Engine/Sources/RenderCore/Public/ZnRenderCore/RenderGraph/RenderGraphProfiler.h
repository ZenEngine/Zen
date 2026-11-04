#pragma once
#include <ZnRenderCore/RenderCoreApi.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnCore/Strings/String.h>
#include <mutex>
#include <span>
#include <vector>

namespace zen
{
	/**
	* RenderGraphのパスごとのGPU時間を計測するプロファイラ。
	*
	* フレームを跨いで生存する(RenderGraphResourcePoolと同様に永続)。
	* RenderGraphがパス境界で書いたタイムスタンプを、MaxFramesInFlightフレーム遅れで回収し、
	* パス名と対応付けた時間に変換する。結果はGetLatestTimings()とJSONダンプ(gpuTimings)で参照できる。
	*/
	class ZNRENDERCORE_API RenderGraphProfiler final
	{
	public:
		explicit RenderGraphProfiler(rhi::Device& device);

		RenderGraphProfiler(const RenderGraphProfiler&) = delete;
		RenderGraphProfiler& operator=(const RenderGraphProfiler&) = delete;

		struct PassTiming final
		{
			String passName{};
			rhi::CommandQueueType queue{ rhi::CommandQueueType::Graphics };
			double milliseconds{ 0.0 };
			// 開始・終了 = そのフレームのグラフィックスキューの最初のタイムスタンプからの ms(タイムライン用。ShadowCache.md §14.3)。
			// 別のキューの値は、キューのタイムスタンプが同じ時計のときだけ比べられる(RHI は較正していない = 出力で確かめる)。
			double beginMs{ 0.0 };
			double endMs{ 0.0 };
		};

		/**
		* フレーム先頭(Device::BeginFrameの後、RenderGraph構築の前)に呼ぶこと。
		* MaxFramesInFlight前のフレームの計測結果を回収する。
		*/
		void BeginFrame();

		/** 直近に回収できたフレームのパス別GPU時間。 */
		[[nodiscard]] const std::vector<PassTiming>& GetLatestTimings() const { return _latestTimings; }

		/**
		* 直近フレームの GPU 壁時計時間(グラフィックスキューの最初のタイムスタンプ → 最後のタイムスタンプ)。
		* パス合計と違い、async compute で重なった時間を二重に数えない「フレームが GPU を占有した実時間」。
		* (異キューのタイムスタンプは比較できないため、コンピュートキューのパスは含めない。フレーム終端で
		*  グラフィックスが最後のコンピュートバッチを待つ設計なので、このスパンが実質のフレーム時間になる。)
		*/
		[[nodiscard]] double GetLatestGpuFrameMs() const noexcept { return _latestGpuFrameMs; }

		/** RenderGraphが実行時に呼ぶ内部API。パスのタイムスタンプ範囲を記録する。 */
		void RecordPassRange(const char8_t* passName, rhi::CommandQueueType queue, uint32_t beginTimestamp, uint32_t endTimestamp);

	private:
		struct PassRange final
		{
			String passName{};
			rhi::CommandQueueType queue{ rhi::CommandQueueType::Graphics };
			uint32_t beginTimestamp{ 0 };
			uint32_t endTimestamp{ 0 };
		};

		rhi::Device& _device;
		std::vector<PassRange> _ringRanges[rhi::MaxFramesInFlight]{};
		std::mutex _recordMutex{}; // RecordPassRange は並列記録スレッドから呼ばれる
		uint64_t _frameCount{ 0 };
		uint32_t _ringIndex{ 0 };
		std::vector<PassTiming> _latestTimings{};
		double _latestGpuFrameMs{ 0.0 }; // 先頭→最後のタイムスタンプ差(グラフィックスキュー)
	};
}
