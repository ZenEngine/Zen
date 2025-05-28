#pragma once
#include "BuildConfig.h"

#if ZEN_PLATFORM_WINDOWS
	#include "Windows/WindowsPlatform.h"
#endif

#ifndef ZEN_ASSUME
	#if defined(__clang__)
		#define ZEN_ASSUME(x) __builtin_assume(x)
	#elif defined(_MSC_VER)
		#define ZEN_ASSUME(x) __assume(x)
	#else
		#define ZEN_ASSUME(x)
	#endif
#endif