#pragma once
#include <ZnCore/Hal/PlatformInstant.h>
#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace zen
{
	// 位相の区切り(EngineLoop::Tick の実行順)。
	//   BeginFrame = Device::BeginFrame(N-MaxFramesInFlight のフェンス待ち=GPU 律速ならここが膨らむ)+回収
	//   Sim        = PumpLoads〜PreRender tick(入力・UI 配送・カメラ・Update・自動化フック)〜遅延破棄 flush
	//   PreDraw    = 可視化・ギズモ・ゲームUI の layout/paint・viewport draw item 発行(ゲーム側の準備)
	//   Extract    = ExtractFrame(FlushChangedEntities〜UpdateSkinnedFrames〜フレームパケットの組み立て〜Uploads.Flush〜公開。
	//                ゲーム側 → 描画側の受け渡しはここだけ)
	//   Render     = UiApplication::Tick(OS メッセージ+グラフ構築/記録/Submit)から待ちを除いた CPU 実作業
	//   RenderWait = Render 内の待ち(frame latency ゲート+Present)。GPU 律速ならここが膨らむ
	//   PostRender = PostRender tick+フレーム末処理+Device::EndFrame
	enum class FramePhase : uint8_t { BeginFrame, Sim, Extract, PreDraw, Render, RenderWait, PostRender, Count };

	// Tick 内のローカル変数が位相を跨ぐのでスコープ型にせず、Begin(次位相) が前位相を閉じるマーカー式。
	class FramePhaseTimer final
	{
	public:
		void Begin(const FramePhase phase)
		{
			Close();
			_current = phase;
			_start = PlatformInstant::Now();
		}

		// 閉じ済み位相の時間の一部を別位相へ付け替える(Render 内の待ちを RenderWait へ分離する用)。
		void Move(const FramePhase from, const FramePhase to, const double ms)
		{
			_frameMs[static_cast<size_t>(from)] -= ms;
			_frameMs[static_cast<size_t>(to)] += ms;
		}

		// 別のスレッドで測った時間を位相へ足す(sim と描画を重ねるモードの Render)。
		void Add(const FramePhase phase, const double ms)
		{
			_frameMs[static_cast<size_t>(phase)] += ms;
		}

		// このフレームで回収できた GPU 壁時計(ms)を足す。0 = 未回収(描画していない・MaxFramesInFlight 前の計測が無い)は
		// 平均の分母に入れない(位相のフレーム数とは別に数える)。
		void AddGpuFrameMs(const double ms)
		{
			if (ms <= 0.0)
			{
				return;
			}
			_gpuSumMs += ms;
			_gpuMaxMs = (std::max)(_gpuMaxMs, ms);
			++_gpuFrames;
		}

		// 最終位相を閉じて集計する。intervalFrames<=0 なら蓄積を捨てる(CVar を切った後に古い値を残さない)。
		void EndFrame(int32_t intervalFrames);

	private:
		void Close()
		{
			if (_current != FramePhase::Count)
			{
				_frameMs[static_cast<size_t>(_current)] += _start.ElapsedAsSeconds() * 1000.0;
			}
		}

		void Reset()
		{
			_frames = 0;
			for (size_t i{ 0 }; i < std::size(_sumMs); ++i)
			{
				_sumMs[i] = 0.0;
				_maxMs[i] = 0.0;
			}
			_gpuFrames = 0;
			_gpuSumMs = 0.0;
			_gpuMaxMs = 0.0;
		}

		static constexpr size_t kCount{ static_cast<size_t>(FramePhase::Count) };
		PlatformInstant _start{};
		FramePhase _current{ FramePhase::Count };
		uint32_t _frames{ 0 };
		double _frameMs[kCount]{};
		double _sumMs[kCount]{};
		double _maxMs[kCount]{};
		// GPU 壁時計(回収できたフレームだけ)。位相とは別の分母。
		uint32_t _gpuFrames{ 0 };
		double _gpuSumMs{ 0.0 };
		double _gpuMaxMs{ 0.0 };
	};
}
