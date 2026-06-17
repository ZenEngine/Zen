#pragma once

/*
CPU profiling abstraction.

Policy:
- Tracy is the current CPU profiling backend. It is cross-platform and gives us
  frame marks, zones, lock/allocation views, sampling, and low overhead.
- User code should use only the ZEN_PROFILE_* macros below. That keeps the
  backend replaceable if we later add PIX CPU events or another profiler.
- Profiling is disabled by default. Define ZEN_PROFILE_ENABLED=1 and
  ZEN_PROFILE_BACKEND_TRACY to enable the Tracy backend.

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

#else

#define ZEN_PROFILE_ACTIVE 0
#define ZEN_PROFILE_FRAME_MARK()             ((void)0)
#define ZEN_PROFILE_FRAME_MARK_NAMED(name)   ((void)0)
#define ZEN_PROFILE_ZONE()                   ((void)0)
#define ZEN_PROFILE_ZONE_NAMED(name)         ((void)0)
#define ZEN_PROFILE_ZONE_COLOR(name, color)  ((void)0)
#define ZEN_PROFILE_ZONE_TEXT(text, size)    ((void)0)
#define ZEN_PROFILE_ZONE_NAME(text, size)    ((void)0)
#define ZEN_PROFILE_THREAD_NAME(name)        ((void)0)
#define ZEN_PROFILE_PLOT(name, value)        ((void)0)
#define ZEN_PROFILE_MESSAGE(text, size)      ((void)0)

#endif
