#pragma once
#include <ZnEntry/EngineLoop.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Hal/PlatformInstant.h>
#include <ZnCore/Profiling/Profiler.h>
#include <ZnRenderer/RenderSceneWriteGate.h>
#include <ZnRhi/Rhi.h>
#include <ZnUi/UiApplication.h>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>

namespace zen
{
	/**
	* 描画の連鎖(sim と描画を重ねるモード): フレームの描画(UiApplication::DrawWindows = 全窓のグラフ構築・記録・Submit・Present・
	* 描画フレームを閉じる)を走らせるスレッド。ゲームスレッドは Kick で 1 フレームぶんを渡し、Wait で完了を待つ。同時に渡せるのは 1 フレーム。
	* TaskSystem のタスクにしないのは、worker の上では ParallelFor が inline(直列)になり、描画の並列記録が効かなくなるため。
	*/
	struct EngineLoop::RenderChain final
	{
		enum class State : uint8_t { Idle, Requested, Running, Done };

		explicit RenderChain(rhi::Device& gpu)
			: device{ gpu }
			, thread{ [this]() { Run(); } }
		{
		}

		~RenderChain()
		{
			{
				const std::scoped_lock lock{ mutex };
				quit = true;
			}
			wake.notify_all();
			if (thread.joinable())
			{
				thread.join();
			}
		}

		void Kick()
		{
			{
				const std::scoped_lock lock{ mutex };
				ZEN_ASSERT_MSG(state == State::Idle, u8"描画の連鎖が前のフレームを処理し終える前に、次のフレームを渡した");
				state = State::Requested;
			}
			wake.notify_all();
		}

		/** 手持ちのフレームを処理し終えるまで待つ。戻り値 = 待った秒数(渡していなければ 0)。 */
		double Wait()
		{
			std::unique_lock lock{ mutex };
			if (state == State::Idle)
			{
				return 0.0;
			}
			const PlatformInstant start{ PlatformInstant::Now() };
			done.wait(lock, [this]() { return state == State::Done; });
			state = State::Idle;
			// 描画の連鎖は止まった = デバイスを触るのは、待っていたこのスレッド(ゲームスレッド)へ戻る。
			device.TransferResourceOwnerToCurrentThread();
			return start.ElapsedAsSeconds();
		}

		void Run()
		{
			ZEN_PROFILE_THREAD_NAME("RenderChain");
			RenderSceneWriteGate::MarkRenderChainThread(true);
			for (;;)
			{
				{
					std::unique_lock lock{ mutex };
					wake.wait(lock, [this]() { return quit || state == State::Requested; });
					if (quit)
					{
						return;
					}
					state = State::Running;
				}
				const PlatformInstant start{ PlatformInstant::Now() };
				// このフレームの間、デバイスを触るのはこのスレッド(ゲームスレッドは、次の同期点の頭で完了を待つまで触らない)。
				device.TransferResourceOwnerToCurrentThread();
				UiApplication::GetInstance()->DrawWindows();
				{
					const std::scoped_lock lock{ mutex };
					renderSeconds = start.ElapsedAsSeconds();
					state = State::Done;
				}
				done.notify_all();
			}
		}

		std::mutex mutex{};
		std::condition_variable wake{};
		std::condition_variable done{};
		rhi::Device& device;
		State state{ State::Idle };
		bool quit{ false };
		double renderSeconds{ 0.0 }; // 最後のフレームの描画の所要時間(Wait の後にゲームスレッドが読む)
		std::thread thread;          // 最後に宣言(ほかのメンバの初期化の後に起動する)
	};
}
