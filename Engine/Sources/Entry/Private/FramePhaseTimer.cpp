#include "FramePhaseTimer.h"
#include "EngineLoopLog.h"
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Profiling/Profiler.h>
#include <iterator>

namespace zen
{
	void FramePhaseTimer::EndFrame(const int32_t intervalFrames)
	{
		Close();
		_current = FramePhase::Count;

		static constexpr const char* kPlotNames[]{ "Phase BeginFrame ms", "Phase Sim ms", "Phase Extract ms",
			"Phase PreDraw ms", "Phase Render ms", "Phase RenderWait ms", "Phase PostRender ms" };
		static_assert(std::size(kPlotNames) == static_cast<size_t>(FramePhase::Count));
		for (size_t i{ 0 }; i < std::size(_frameMs); ++i)
		{
			ZEN_PROFILE_PLOT(kPlotNames[i], _frameMs[i]);
			_sumMs[i] += _frameMs[i];
			_maxMs[i] = (std::max)(_maxMs[i], _frameMs[i]);
			_frameMs[i] = 0.0;
		}
		++_frames;

		if (intervalFrames <= 0)
		{
			Reset();
			return;
		}
		if (_frames < static_cast<uint32_t>(intervalFrames))
		{
			return;
		}
		const double inv{ 1.0 / static_cast<double>(_frames) };
		const auto avg = [&](const FramePhase phase) { return _sumMs[static_cast<size_t>(phase)] * inv; };
		const auto peak = [&](const FramePhase phase) { return _maxMs[static_cast<size_t>(phase)]; };
		ZEN_LOG(LogEngineLoop, Info,
			u8"[FramePhases] {Frames}f avg(max) ms: BeginFrame {A0:.3f}({M0:.3f}) Sim {A1:.3f}({M1:.3f}) "
			u8"Extract {A2:.3f}({M2:.3f}) PreDraw {A3:.3f}({M3:.3f}) Render {A4:.3f}({M4:.3f}) "
			u8"RenderWait {A6:.3f}({M6:.3f}) PostRender {A5:.3f}({M5:.3f})",
			_frames,
			avg(FramePhase::BeginFrame), peak(FramePhase::BeginFrame),
			avg(FramePhase::Sim), peak(FramePhase::Sim),
			avg(FramePhase::Extract), peak(FramePhase::Extract),
			avg(FramePhase::PreDraw), peak(FramePhase::PreDraw),
			avg(FramePhase::Render), peak(FramePhase::Render),
			avg(FramePhase::RenderWait), peak(FramePhase::RenderWait),
			avg(FramePhase::PostRender), peak(FramePhase::PostRender));
		// GPU 壁時計は回収できたフレームだけで平均する(N は位相の {Frames} と一致しないことがある)。
		// 1 つも回収できなかった区間(ヘッドレス・全窓非表示)は行を出さない。
		if (_gpuFrames > 0)
		{
			ZEN_LOG(LogEngineLoop, Info, u8"[GpuFrame] {N}f avg(max) ms: {Avg:.3f}({Max:.3f})",
				_gpuFrames, _gpuSumMs / static_cast<double>(_gpuFrames), _gpuMaxMs);
		}
		Reset();
	}
}
