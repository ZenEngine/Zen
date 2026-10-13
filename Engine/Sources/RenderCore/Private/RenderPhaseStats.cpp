#include <ZnRenderCore/RenderPhaseStats.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Hal/PlatformInstant.h>
#include <ZnCore/Logging/Log.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <string>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogRenderPhases, Info, All);

		// 描画の CPU 内訳(stats.FramePhases の Render の中身)。N>0 で N フレームごとに平均(最大)を 1 行でログへ出す(全構成で有効)。
		// Tracy 有効時は同じ値をフレームごとに plot する("Render * ms")。計測していないときは区間が時刻を読まない。
		CVarInt GCVarStatsRenderPhases{ u8"stats.RenderPhases", 0,
			u8"描画の CPU 内訳(シーンの準備・RT・ストリーミングの見積もり・収集・RenderGraph の Compile / 記録 / 提出)を N フレームごとにログ出力(0=Off)。"
			u8"区間は Docs/Design/RenderPhaseStats.md" };

		constexpr size_t kRenderPhaseZoneCount{ static_cast<size_t>(RenderPhaseZone::Count) };

		constexpr const char8_t* kRenderPhaseZoneNames[]{
			u8"PrepareScene", u8"CollectPrepareScene", u8"RtGate", u8"RtBlasSweep", u8"RtRetainCheck", u8"RtCollect", u8"RtSurfaceBake", u8"RtTable",
			u8"RtPass", u8"RtBuildTlasRecord", u8"GiPrepareFrame", u8"ViewBuild", u8"CollectDrawSerial", u8"CollectDrawParallel",
			u8"StreamAccumulate", u8"StreamBeginFrame", u8"UploadsFlush", u8"GraphCompile", u8"GraphRecord", u8"GraphSubmit",
			u8"MeshEndFrame" };
		static_assert(std::size(kRenderPhaseZoneNames) == kRenderPhaseZoneCount, "RenderPhaseZone と区間名の数を揃えること");

		// Tracy の plot 名は寿命の続く文字列が要る(リテラルの表)。
		constexpr const char* kRenderPhasePlotNames[]{
			"Render PrepareScene ms", "Render CollectPrepareScene ms", "Render RtGate ms", "Render RtBlasSweep ms", "Render RtRetainCheck ms", "Render RtCollect ms",
			"Render RtSurfaceBake ms", "Render RtTable ms", "Render RtPass ms", "Render RtBuildTlasRecord ms", "Render GiPrepareFrame ms",
			"Render ViewBuild ms", "Render CollectDrawSerial ms", "Render CollectDrawParallel ms", "Render StreamAccumulate ms",
			"Render StreamBeginFrame ms", "Render UploadsFlush ms", "Render GraphCompile ms", "Render GraphRecord ms",
			"Render GraphSubmit ms", "Render MeshEndFrame ms" };
		static_assert(std::size(kRenderPhasePlotNames) == kRenderPhaseZoneCount, "RenderPhaseZone と plot 名の数を揃えること");

		// 単調時計の基準(区間は差だけを使う)。
		const PlatformInstant g_renderPhaseBase{ PlatformInstant::Now() };

		// 今フレームの区間(どのスレッドからも足す)。EndFrame(ゲームスレッド)が取り出して 0 に戻す。
		std::atomic<bool> g_renderPhaseEnabled{ false };
		std::atomic<uint64_t> g_renderPhaseFrameNanos[kRenderPhaseZoneCount]{};
		std::atomic<uint32_t> g_renderPhaseFrameCalls[kRenderPhaseZoneCount]{};

		// N フレームぶんの集計(EndFrame だけが触る)。
		struct RenderPhaseAccumulator final
		{
			uint32_t frames{ 0 };
			double sumMs[kRenderPhaseZoneCount]{};
			double maxMs[kRenderPhaseZoneCount]{};
			uint64_t calls[kRenderPhaseZoneCount]{};
		};
		RenderPhaseAccumulator g_renderPhaseAccumulator{};
	}

	namespace RenderPhaseStats
	{
		bool IsEnabled() noexcept
		{
			return g_renderPhaseEnabled.load(std::memory_order_relaxed);
		}

		double NowSeconds() noexcept
		{
			return g_renderPhaseBase.ElapsedAsSeconds();
		}

		void Add(const RenderPhaseZone zone, const double seconds, const bool countCall) noexcept
		{
			const size_t index{ static_cast<size_t>(zone) };
			if (index >= kRenderPhaseZoneCount)
			{
				return;
			}
			const double clamped{ seconds > 0.0 ? seconds : 0.0 };
			g_renderPhaseFrameNanos[index].fetch_add(static_cast<uint64_t>(clamped * 1.0e9), std::memory_order_relaxed);
			if (countCall)
			{
				g_renderPhaseFrameCalls[index].fetch_add(1u, std::memory_order_relaxed);
			}
		}

		void EndFrame()
		{
			const int32_t interval{ GCVarStatsRenderPhases.Get() };
			const bool measured{ g_renderPhaseEnabled.load(std::memory_order_relaxed) };
			// 今フレームの分を取り出す(計測していなかったフレームの端数も必ず捨てる)。
			double frameMs[kRenderPhaseZoneCount]{};
			uint32_t frameCalls[kRenderPhaseZoneCount]{};
			for (size_t i{ 0 }; i < kRenderPhaseZoneCount; ++i)
			{
				frameMs[i] = static_cast<double>(g_renderPhaseFrameNanos[i].exchange(0, std::memory_order_relaxed)) * 1.0e-6;
				frameCalls[i] = g_renderPhaseFrameCalls[i].exchange(0u, std::memory_order_relaxed);
			}
			// 次のフレームから数えるか(フレームの途中で切り替えても半端なフレームを集計に入れない)。
			g_renderPhaseEnabled.store(interval > 0, std::memory_order_relaxed);
			if (!measured || interval <= 0)
			{
				g_renderPhaseAccumulator = RenderPhaseAccumulator{};
				return;
			}

			RenderPhaseAccumulator& acc{ g_renderPhaseAccumulator };
			for (size_t i{ 0 }; i < kRenderPhaseZoneCount; ++i)
			{
				ZEN_PROFILE_PLOT(kRenderPhasePlotNames[i], frameMs[i]);
				acc.sumMs[i] += frameMs[i];
				acc.maxMs[i] = (std::max)(acc.maxMs[i], frameMs[i]);
				acc.calls[i] += frameCalls[i];
			}
			++acc.frames;
			if (acc.frames < static_cast<uint32_t>(interval))
			{
				return;
			}

			// 1 行: 「名前 平均(最大)」。1 フレームあたりの回数が 1 でない区間(view ごと・グラフごと・来なかった)は「xN」を付ける。
			const double inv{ 1.0 / static_cast<double>(acc.frames) };
			std::string zones{};
			zones.reserve(kRenderPhaseZoneCount * 40);
			for (size_t i{ 0 }; i < kRenderPhaseZoneCount; ++i)
			{
				char buffer[96]{};
				const double callsPerFrame{ static_cast<double>(acc.calls[i]) * inv };
				const int32_t written{ std::abs(callsPerFrame - 1.0) < 1.0e-9
					? std::snprintf(buffer, sizeof(buffer), " %s %.3f(%.3f)",
						reinterpret_cast<const char*>(kRenderPhaseZoneNames[i]), acc.sumMs[i] * inv, acc.maxMs[i])
					: std::snprintf(buffer, sizeof(buffer), " %s %.3f(%.3f)x%.2f",
						reinterpret_cast<const char*>(kRenderPhaseZoneNames[i]), acc.sumMs[i] * inv, acc.maxMs[i], callsPerFrame) };
				if (written > 0)
				{
					zones.append(buffer, (std::min)(static_cast<size_t>(written), sizeof(buffer) - 1));
				}
			}
			ZEN_LOG(LogRenderPhases, Info, u8"[RenderPhases] {Frames}f avg(max) ms:{Zones}",
				acc.frames, reinterpret_cast<const char8_t*>(zones.c_str()));
			g_renderPhaseAccumulator = RenderPhaseAccumulator{};
		}

		const char8_t* ZoneLabel(const RenderPhaseZone zone) noexcept
		{
			const size_t index{ static_cast<size_t>(zone) };
			return index < kRenderPhaseZoneCount ? kRenderPhaseZoneNames[index] : u8"?";
		}
	}
}
