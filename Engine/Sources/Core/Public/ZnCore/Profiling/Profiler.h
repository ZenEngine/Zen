#pragma once

/*
CPU profiling abstraction.

Policy:
- Two selectable CPU backends (mutually exclusive, compile-time):
    * Tracy (ZEN_PROFILE_BACKEND_TRACY): cross-platform, frame marks, zones,
      lock/allocation views, sampling, low overhead.
    * PIX   (ZEN_PROFILE_BACKEND_PIX): Windows only. Emits CPU-thread PIX events
      (PIXBeginEvent/PIXEndEvent) so a PIX *Timing Capture* shows CPU + GPU on one
      timeline (GPU markers come from Rhi's ZEN_GPU_EVENT). Requires USE_PIX.
- User code should use only the ZEN_PROFILE_* macros below, so the backend stays
  replaceable.
- Profiling is disabled by default. Define ZEN_PROFILE_ENABLED=1 and exactly one of
  ZEN_PROFILE_BACKEND_TRACY / ZEN_PROFILE_BACKEND_PIX to enable it.

Typical usage:
	void Foo()
	{
		ZEN_PROFILE_ZONE();
		ZEN_PROFILE_ZONE_NAMED("Phase");
	}

Call ZEN_PROFILE_FRAME_MARK() once at the end of the main loop.
*/

#ifndef ZEN_PROFILE_ENABLED
#define ZEN_PROFILE_ENABLED 0
#endif

#if ZEN_PROFILE_ENABLED && defined(ZEN_PROFILE_BACKEND_TRACY)

#include <tracy/Tracy.hpp>
#include <tracy/TracyC.h>
#include <cstring>

#define ZEN_PROFILE_ACTIVE 1
#define ZEN_PROFILE_FRAME_MARK()             FrameMark
#define ZEN_PROFILE_FRAME_MARK_NAMED(name)   FrameMarkNamed(name)
#define ZEN_PROFILE_ZONE()                   ZoneScoped
#define ZEN_PROFILE_ZONE_NAMED(name)         ZoneScopedN(name)
#define ZEN_PROFILE_ZONE_COLOR(name, color)  ZoneScopedNC(name, color)
#define ZEN_PROFILE_ZONE_TEXT(text, size)    ZoneText(text, size)
#define ZEN_PROFILE_ZONE_NAME(text, size)    ZoneName(text, size)
#define ZEN_PROFILE_THREAD_NAME(name)        tracy::SetThreadName(name)
#define ZEN_PROFILE_PLOT(name, value)        TracyPlot(name, value)
#define ZEN_PROFILE_MESSAGE(text, size)      TracyMessage(text, size)

#elif ZEN_PROFILE_ENABLED && defined(ZEN_PROFILE_BACKEND_PIX) && defined(USE_PIX)

#include <ZnCore/Profiling/PixCpuMarkers.h>

#define ZEN_PROFILE_ACTIVE 1
// フレーム境界は Timing Capture では Present から得られるが、ナビ用に点マーカーを1つ置く。
#define ZEN_PROFILE_FRAME_MARK()             ZEN_PIX_CPU_MARKER("Frame")
#define ZEN_PROFILE_FRAME_MARK_NAMED(name)   ZEN_PIX_CPU_MARKER(name)
#define ZEN_PROFILE_ZONE()                   ZEN_PIX_CPU_ZONE(__FUNCTION__)
#define ZEN_PROFILE_ZONE_NAMED(name)         ZEN_PIX_CPU_ZONE(name)
#define ZEN_PROFILE_ZONE_COLOR(name, color)  ZEN_PIX_CPU_ZONE_COLOR(name, color)
// PIX の CPU 区間はテキスト付与 API を持たないため、区間名で表現する(text/name 付与は no-op)。
// no-op でも引数を sizeof で「使用済み」にして C4189(未使用変数/WX)を防ぐ(評価はしない=副作用なし)。
#define ZEN_PROFILE_ZONE_TEXT(text, size)    ((void)sizeof(text), (void)sizeof(size))
#define ZEN_PROFILE_ZONE_NAME(text, size)    ((void)sizeof(text), (void)sizeof(size))
// スレッド名は OS のスレッド記述子(PIX が拾う)。ここでは Profiler 層から触らず no-op。
#define ZEN_PROFILE_THREAD_NAME(name)        ((void)sizeof(name))
// PIXReportCounter はワイド名必須(実行時文字列を渡せない)ため PLOT は非対応(no-op)。
#define ZEN_PROFILE_PLOT(name, value)        ((void)sizeof(name), (void)sizeof(value))
#define ZEN_PROFILE_MESSAGE(text, size)      ZEN_PIX_CPU_MARKER(text)

#else

// profiling 無効時の no-op。引数を持つものは sizeof で「使用済み」にして C4189(未使用変数/WX)を防ぐ
// (sizeof は評価しないので副作用なし・実行時コストゼロ)。
#define ZEN_PROFILE_ACTIVE 0
#define ZEN_PROFILE_FRAME_MARK()             ((void)0)
#define ZEN_PROFILE_FRAME_MARK_NAMED(name)   ((void)sizeof(name))
#define ZEN_PROFILE_ZONE()                   ((void)0)
#define ZEN_PROFILE_ZONE_NAMED(name)         ((void)sizeof(name))
#define ZEN_PROFILE_ZONE_COLOR(name, color)  ((void)sizeof(name), (void)sizeof(color))
#define ZEN_PROFILE_ZONE_TEXT(text, size)    ((void)sizeof(text), (void)sizeof(size))
#define ZEN_PROFILE_ZONE_NAME(text, size)    ((void)sizeof(text), (void)sizeof(size))
#define ZEN_PROFILE_THREAD_NAME(name)        ((void)sizeof(name))
#define ZEN_PROFILE_PLOT(name, value)        ((void)sizeof(name), (void)sizeof(value))
#define ZEN_PROFILE_MESSAGE(text, size)      ((void)sizeof(text), (void)sizeof(size))

#endif

/*
実行時文字列の begin/end ゾーン対(RAII スコープを跨げない呼び出し元=managed スクリプト境界等の用)。
契約: 同一スレッドで Begin/End を厳密に対にする(ネスト可・最大深さ 16)。名前は Begin 時にコピーされる。
Profiling 無効時は完全 no-op(呼び出し側の分岐は ZEN_PROFILE_ACTIVE で)。
*/
namespace zen::Profiler
{
#if ZEN_PROFILE_ENABLED && defined(ZEN_PROFILE_BACKEND_TRACY)
	inline thread_local TracyCZoneCtx t_dynamicZones[16]{};
	inline thread_local int t_dynamicZoneDepth{ 0 };

	inline void BeginDynamicZone(const char* nameUtf8, size_t nameLength)
	{
		if (t_dynamicZoneDepth >= 16)
		{
			++t_dynamicZoneDepth; // オーバーフロー分は数だけ合わせる(End で対称に減る)
			return;
		}
		const uint64_t srcloc{ ___tracy_alloc_srcloc_name(
			__LINE__, __FILE__, strlen(__FILE__), "Script", 6, nameUtf8, nameLength, 0) };
		t_dynamicZones[t_dynamicZoneDepth++] = ___tracy_emit_zone_begin_alloc(srcloc, 1);
	}

	inline void EndDynamicZone()
	{
		if (t_dynamicZoneDepth <= 0)
		{
			return; // 対の崩れは黙って無視(プロファイラのためにクラッシュしない)
		}
		--t_dynamicZoneDepth;
		if (t_dynamicZoneDepth < 16)
		{
			___tracy_emit_zone_end(t_dynamicZones[t_dynamicZoneDepth]);
		}
	}
#elif ZEN_PROFILE_ENABLED && defined(ZEN_PROFILE_BACKEND_PIX) && defined(USE_PIX)
	// PIX の CPU イベントは元々 begin/end 対(ネストは PIX 側が管理)。
	inline void BeginDynamicZone(const char* nameUtf8, size_t) { PIXBeginEvent(0ull, "%s", nameUtf8); }
	inline void EndDynamicZone() { PIXEndEvent(); }
#else
	inline void BeginDynamicZone(const char*, size_t) {}
	inline void EndDynamicZone() {}
#endif
}
